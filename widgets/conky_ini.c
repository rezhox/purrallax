// SPDX-License-Identifier: MIT
// Native sandboxed Conky widget parser -> Purrallax RmSkin/RmMeter translator.
// Reuses vendored Lua 5.4.7 and existing RmSkin/RmMeasure/RmMeter rendering
// pipeline so Conky widgets work identically on Linux and Windows with zero
// external dependencies and zero shell execution.

#include "conky_ini.h"

#include "lua/lauxlib.h"
#include "lua/lua.h"
#include "lua/lualib.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define strcasecmp  _stricmp
#define strncasecmp _strnicmp
static FILE *ck_fopen(const char *path, const char *mode) {
    wchar_t wp[1024], wm[16];
    if (!path || !mode) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, 1024) <= 0) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, mode, -1, wm, 16) <= 0) return NULL;
    return _wfopen(wp, wm);
}
static int ck_stat(const char *path, struct stat *st) {
    wchar_t wp[1024];
    if (!path || !st) return -1;
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, 1024) <= 0) return -1;
    struct _stat64i32 s32;
    if (_wstat64i32(wp, &s32) != 0) return -1;
    memset(st, 0, sizeof(*st));
    st->st_mode = s32.st_mode;
    st->st_size = s32.st_size;
    st->st_mtime = s32.st_mtime;
    return 0;
}
#else
#include <strings.h>
#define ck_fopen fopen
#define ck_stat  stat
#endif

static void ck_copy(char *dst, size_t sz, const char *src) {
    if (!dst || sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= sz) n = sz - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void ck_append(char *dst, size_t sz, const char *src) {
    if (!dst || !src || sz == 0) return;
    size_t l = strlen(dst);
    if (l + 1 >= sz) return;
    size_t n = strlen(src);
    if (l + n >= sz) n = sz - 1 - l;
    memcpy(dst + l, src, n);
    dst[l + n] = '\0';
}

static void ck_append_ch(char *dst, size_t sz, char c) {
    size_t l = strlen(dst);
    if (l + 1 < sz) {
        dst[l] = c;
        dst[l + 1] = '\0';
    }
}

static char *ck_trim(char *s) {
    while (*s && (unsigned char)*s <= ' ') s++;
    size_t n = strlen(s);
    while (n > 0 && (unsigned char)s[n - 1] <= ' ') s[--n] = '\0';
    return s;
}

static int ck_has_ext(const char *path, const char *ext) {
    size_t pl = strlen(path), el = strlen(ext);
    if (pl < el) return 0;
    return strcasecmp(path + pl - el, ext) == 0;
}

static int ck_has_substr_ci(const char *hay, const char *ndl) {
    size_t nl = strlen(ndl);
    if (!nl) return 1;
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, ndl, nl) == 0) return 1;
    }
    return 0;
}

static char *ck_read_file(const char *path, size_t *out_len) {
    FILE *fp = ck_fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 2 * 1024 * 1024) { fclose(fp); return NULL; }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

int conky_is_conky_file(const char *path) {
    if (!path || !path[0]) return 0;
    if (ck_has_ext(path, ".conkyrc") || ck_has_ext(path, ".conky")) return 1;
    const char *base = strrchr(path, '/');
    const char *bs = strrchr(path, '\\');
    if (bs && (!base || bs > base)) base = bs;
    base = base ? base + 1 : path;
    if (strcasecmp(base, "conkyrc") == 0 || strcasecmp(base, ".conkyrc") == 0) return 1;
    if (!ck_has_ext(path, ".conf")) return 0;
    FILE *fp = ck_fopen(path, "rb");
    if (!fp) return 0;
    char head[4096];
    size_t n = fread(head, 1, sizeof(head) - 1, fp);
    fclose(fp);
    head[n] = '\0';
    if (ck_has_substr_ci(head, "conky.config") || ck_has_substr_ci(head, "conky.text")) return 1;
    if (strstr(head, "\nTEXT\n") || strstr(head, "\nTEXT\r\n") || strncmp(head, "TEXT\n", 5) == 0) return 1;
    return 0;
}

static void ck_add_unsup(RmSkin *sk, const char *note) {
    if (!sk || !note || !note[0]) return;
    for (int i = 0; i < sk->num_unsupported; i++) {
        if (strcasecmp(sk->unsupported[i], note) == 0) return;
    }
    if (sk->num_unsupported < RM_MAX_UNSUP) {
        ck_copy(sk->unsupported[sk->num_unsupported++], sizeof(sk->unsupported[0]), note);
    }
}

static int ck_parse_color(const char *raw, RmColor *out) {
    if (!raw || !out) return -1;
    char s[64];
    ck_copy(s, sizeof(s), raw);
    char *t = ck_trim(s);
    if (!t[0]) return -1;
    if (strcasecmp(t, "white") == 0)   { *out = (RmColor){ 1.0, 1.0, 1.0, 1.0 }; return 0; }
    if (strcasecmp(t, "black") == 0)   { *out = (RmColor){ 0.0, 0.0, 0.0, 1.0 }; return 0; }
    if (strcasecmp(t, "grey") == 0 || strcasecmp(t, "gray") == 0)
                                       { *out = (RmColor){ 0.65, 0.66, 0.70, 1.0 }; return 0; }
    if (strcasecmp(t, "lightgrey") == 0 || strcasecmp(t, "lightgray") == 0)
                                       { *out = (RmColor){ 0.82, 0.83, 0.86, 1.0 }; return 0; }
    if (strcasecmp(t, "darkgrey") == 0 || strcasecmp(t, "darkgray") == 0)
                                       { *out = (RmColor){ 0.38, 0.40, 0.44, 1.0 }; return 0; }
    if (strcasecmp(t, "red") == 0)     { *out = (RmColor){ 0.96, 0.36, 0.36, 1.0 }; return 0; }
    if (strcasecmp(t, "green") == 0)   { *out = (RmColor){ 0.35, 0.86, 0.55, 1.0 }; return 0; }
    if (strcasecmp(t, "blue") == 0)    { *out = (RmColor){ 0.40, 0.66, 1.0, 1.0 }; return 0; }
    if (strcasecmp(t, "cyan") == 0)    { *out = (RmColor){ 0.32, 0.86, 0.92, 1.0 }; return 0; }
    if (strcasecmp(t, "yellow") == 0)  { *out = (RmColor){ 0.98, 0.84, 0.34, 1.0 }; return 0; }
    if (strcasecmp(t, "orange") == 0)  { *out = (RmColor){ 0.98, 0.60, 0.28, 1.0 }; return 0; }
    if (strcasecmp(t, "purple") == 0 || strcasecmp(t, "magenta") == 0)
                                       { *out = (RmColor){ 0.78, 0.48, 0.96, 1.0 }; return 0; }
    // Handle bare 6-digit hex like "E5E5E5"
    if (t[0] != '#' && strlen(t) == 6) {
        char hx[16];
        snprintf(hx, sizeof(hx), "#%s", t);
        if (rm_parse_color(hx, out) == 0) return 0;
    }
    return rm_parse_color(t, out);
}

static int ck_tok_bold(const char *s) {
    return ck_has_substr_ci(s, "bold") || ck_has_substr_ci(s, "semibold") || ck_has_substr_ci(s, "heavy");
}

static int ck_tok_italic(const char *s) {
    return ck_has_substr_ci(s, "italic") || ck_has_substr_ci(s, "oblique");
}

static void ck_parse_font_full(const char *spec, char *face, size_t face_sz,
                               double *size_out, int *bold_out, int *italic_out) {
    if (!spec || !spec[0]) return;
    char buf[160];
    ck_copy(buf, sizeof(buf), spec);
    char *colon = strchr(buf, ':');
    if (colon) *colon = '\0';
    char *tf = ck_trim(buf);
    if (tf[0]) ck_copy(face, face_sz, tf);
    if (!colon) return;
    *bold_out = 0;
    *italic_out = 0;
    char *p = colon + 1;
    while (p && *p) {
        char *next = strchr(p, ':');
        if (next) *next = '\0';
        char *tk = ck_trim(p);
        if (strncasecmp(tk, "size=", 5) == 0) {
            double sz = strtod(tk + 5, NULL);
            if (sz >= 6.0 && sz <= 160.0) *size_out = sz;
        } else if (strncasecmp(tk, "pixelsize=", 10) == 0) {
            double sz = strtod(tk + 10, NULL);
            if (sz >= 6.0 && sz <= 160.0) *size_out = sz;
        } else if (strncasecmp(tk, "style=", 6) == 0 || strncasecmp(tk, "weight=", 7) == 0) {
            if (ck_tok_bold(tk)) *bold_out = 1;
            if (ck_tok_italic(tk)) *italic_out = 1;
        } else if (strcasecmp(tk, "bold") == 0) {
            *bold_out = 1;
        } else if (strcasecmp(tk, "italic") == 0) {
            *italic_out = 1;
        }
        p = next ? (next + 1) : NULL;
    }
}

typedef struct {
    int update_ms;
    double min_w;
    double min_h;
    double pad_x, pad_y;
    RmColor default_color;
    RmColor palette[10];
    char default_font[96];
    double default_size;
    int default_bold;
    int default_italic;
    int has_bg;
    RmColor bg_color;
    int transparent;
    char lua_load[RM_MAX_LONG];
    char lua_hook[64];
    char text[16384];
} ConkyCfg;

static void ck_init_cfg(ConkyCfg *c) {
    memset(c, 0, sizeof(*c));
    c->update_ms = 1000;
    c->min_w = 260.0;
    c->pad_x = 16.0;
    c->pad_y = 14.0;
    c->default_color = (RmColor){ 0.93, 0.94, 0.96, 1.0 };
    for (int i = 0; i < 10; i++) c->palette[i] = c->default_color;
    ck_copy(c->default_font, sizeof(c->default_font), "Inter");
    c->default_size = 12.0;
    c->transparent = 1;
    c->bg_color = (RmColor){ 0.06, 0.06, 0.08, 0.72 };
}

static void ck_lua_limit(lua_State *L, lua_Debug *ar) {
    (void)ar;
    luaL_error(L, "conky config exceeded instruction limit");
}

static void ck_apply_kv(ConkyCfg *c, const char *k, const char *v) {
    if (!k || !v) return;
    if (strcasecmp(k, "update_interval") == 0) {
        int ms = (int)round(strtod(v, NULL) * 1000.0);
        if (ms < 100) ms = 100;
        if (ms > 60000) ms = 60000;
        c->update_ms = ms;
    } else if (strcasecmp(k, "minimum_width") == 0) {
        double w = strtod(v, NULL);
        if (w >= 80.0 && w <= 1600.0) c->min_w = w;
    } else if (strcasecmp(k, "minimum_height") == 0) {
        double h = strtod(v, NULL);
        if (h >= 40.0 && h <= 1600.0) c->min_h = h;
    } else if (strcasecmp(k, "minimum_size") == 0) {
        double w = 0, h = 0;
        int n = sscanf(v, " %lf %lf", &w, &h);
        if (n >= 1 && w >= 80.0 && w <= 1600.0) c->min_w = w;
        if (n >= 2 && h >= 40.0 && h <= 1600.0) c->min_h = h;
    } else if (strcasecmp(k, "border_inner_margin") == 0) {
        double m = strtod(v, NULL);
        if (m >= 0.0 && m <= 64.0) { c->pad_x = m; c->pad_y = m; }
    } else if (strcasecmp(k, "default_color") == 0) {
        ck_parse_color(v, &c->default_color);
    } else if (strncasecmp(k, "color", 5) == 0 && k[5] >= '0' && k[5] <= '9' && k[6] == '\0') {
        ck_parse_color(v, &c->palette[k[5] - '0']);
    } else if (strcasecmp(k, "font") == 0) {
        ck_parse_font_full(v, c->default_font, sizeof(c->default_font),
                           &c->default_size, &c->default_bold, &c->default_italic);
    } else if (strcasecmp(k, "own_window_transparent") == 0) {
        c->transparent = (strcasecmp(v, "true") == 0 || strcasecmp(v, "yes") == 0 || strcmp(v, "1") == 0);
    } else if (strcasecmp(k, "own_window_colour") == 0 || strcasecmp(k, "own_window_color") == 0) {
        if (ck_parse_color(v, &c->bg_color) == 0) c->has_bg = 1;
    } else if (strcasecmp(k, "own_window_argb_value") == 0) {
        double a = strtod(v, NULL);
        if (a >= 0.0 && a <= 255.0) c->bg_color.a = a / 255.0;
    } else if (strcasecmp(k, "lua_load") == 0) {
        if (v[0] && strstr(v, "..") == NULL) ck_copy(c->lua_load, sizeof(c->lua_load), v);
    } else if (strcasecmp(k, "lua_draw_hook_pre") == 0 || strcasecmp(k, "lua_draw_hook_post") == 0) {
        ck_copy(c->lua_hook, sizeof(c->lua_hook), v);
    }
}

static int ck_parse_lua_cfg(const char *src, ConkyCfg *c) {
    lua_State *L = luaL_newstate();
    if (!L) return -1;
    // Safe sandboxed libraries only (no os, io, package, debug)
    static const luaL_Reg safe_libs[] = {
        { LUA_GNAME, luaopen_base },
        { LUA_TABLIBNAME, luaopen_table },
        { LUA_STRLIBNAME, luaopen_string },
        { LUA_MATHLIBNAME, luaopen_math },
        { LUA_UTF8LIBNAME, luaopen_utf8 },
        { NULL, NULL }
    };
    for (const luaL_Reg *lib = safe_libs; lib->func; lib++) {
        luaL_requiref(L, lib->name, lib->func, 1);
        lua_pop(L, 1);
    }
    const char *blocked[] = { "dofile", "loadfile", "load", "require", NULL };
    for (int i = 0; blocked[i]; i++) { lua_pushnil(L); lua_setglobal(L, blocked[i]); }
    lua_newtable(L);
    lua_setglobal(L, "conky");
    lua_sethook(L, ck_lua_limit, LUA_MASKCOUNT, 200000);
    int ok = (luaL_dostring(L, src) == LUA_OK);
    if (ok) {
        lua_getglobal(L, "conky");
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "config");
            if (lua_istable(L, -1)) {
                lua_pushnil(L);
                while (lua_next(L, -2) != 0) {
                    if (lua_type(L, -2) == LUA_TSTRING) {
                        const char *k = lua_tostring(L, -2);
                        char vb[256] = "";
                        int vt = lua_type(L, -1);
                        if (vt == LUA_TSTRING) ck_copy(vb, sizeof(vb), lua_tostring(L, -1));
                        else if (vt == LUA_TNUMBER) snprintf(vb, sizeof(vb), "%.6g", lua_tonumber(L, -1));
                        else if (vt == LUA_TBOOLEAN) ck_copy(vb, sizeof(vb), lua_toboolean(L, -1) ? "true" : "false");
                        if (vb[0]) ck_apply_kv(c, k, vb);
                    }
                    lua_pop(L, 1);
                }
            }
            lua_pop(L, 1);
            lua_getfield(L, -1, "text");
            if (lua_isstring(L, -1)) {
                ck_copy(c->text, sizeof(c->text), lua_tostring(L, -1));
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
    lua_close(L);
    return ok ? 0 : -1;
}

static int ck_parse_legacy_cfg(const char *src, ConkyCfg *c) {
    char *copy = (char *)malloc(strlen(src) + 1);
    if (!copy) return -1;
    strcpy(copy, src);
    int in_text = 0;
    char *p = copy;
    while (p && *p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        size_t len = strlen(p);
        if (len > 0 && p[len - 1] == '\r') p[--len] = '\0';
        if (!in_text) {
            char *t = ck_trim(p);
            if (!t[0] || t[0] == '#') {
                // skip comment
            } else if (strcmp(t, "TEXT") == 0) {
                in_text = 1;
            } else {
                char *sp = t;
                while (*sp && *sp != ' ' && *sp != '\t') sp++;
                if (*sp) {
                    *sp++ = '\0';
                    ck_apply_kv(c, ck_trim(t), ck_trim(sp));
                }
            }
        } else {
            if (c->text[0]) ck_append_ch(c->text, sizeof(c->text), '\n');
            ck_append(c->text, sizeof(c->text), p);
        }
        p = nl ? (nl + 1) : NULL;
    }
    free(copy);
    return 0;
}

static const char *ck_add_measure(RmSkin *sk, RmMeasureKind kind, const char *arg1, int idx, int total, int invert) {
    if (sk->num_measures >= RM_MAX_MEASURES) return NULL;
    RmMeasure *m = &sk->measures[sk->num_measures];
    memset(m, 0, sizeof(*m));
    snprintf(m->name, sizeof(m->name), "CkM%d", sk->num_measures + 1);
    m->kind = kind;
    m->min_val = 0.0;
    m->max_val = 100.0;
    m->total = total;
    m->invert = invert;
    m->if_last_state = -1;
    switch (kind) {
        case RM_M_TIME:
            ck_copy(m->format, sizeof(m->format), (arg1 && arg1[0]) ? arg1 : "%H:%M");
            break;
        case RM_M_CPU:
            m->cpu_index = idx;
            break;
        case RM_M_DISK:
            ck_copy(m->drive, sizeof(m->drive), (arg1 && arg1[0]) ? arg1 : "/");
            break;
        case RM_M_SYSINFO:
            ck_copy(m->sysinfo_type, sizeof(m->sysinfo_type), (arg1 && arg1[0]) ? arg1 : "OS_VERSION");
            break;
        case RM_M_HWMON:
            ck_copy(m->sensor_type, sizeof(m->sensor_type), "cpu_temp");
            break;
        default:
            break;
    }
    sk->num_measures++;
    return m->name;
}

static RmMeter *ck_new_meter(RmSkin *sk, RmMeterKind kind, double x, double y) {
    if (sk->num_meters >= RM_MAX_METERS) return NULL;
    RmMeter *mt = &sk->meters[sk->num_meters];
    memset(mt, 0, sizeof(*mt));
    snprintf(mt->name, sizeof(mt->name), "CkT%d", sk->num_meters + 1);
    mt->kind = kind;
    mt->has_x = 1; mt->has_y = 1;
    mt->x = x; mt->y = y;
    snprintf(mt->x_expr, sizeof(mt->x_expr), "%.1f", x);
    snprintf(mt->y_expr, sizeof(mt->y_expr), "%.1f", y);
    mt->image_alpha = 1.0;
    mt->font_size = 12.0;
    mt->font_color = (RmColor){ 0.93, 0.94, 0.96, 1.0 };
    mt->bar_color = (RmColor){ 0.56, 0.78, 1.0, 0.95 };
    sk->num_meters++;
    return mt;
}

static void ck_emit_text(RmSkin *sk, const char *text, const char *mnames[], int mcnt,
                         double x, double y, const char *font, double fsz, int bold, int italic,
                         RmColor col, RmAlign align, double box_w, int autoscale, int decimals, int percentual) {
    if (!text || !text[0]) return;
    RmMeter *mt = ck_new_meter(sk, RM_T_STRING, x, y);
    if (!mt) return;
    ck_copy(mt->text, sizeof(mt->text), text);
    ck_copy(mt->font_face, sizeof(mt->font_face), font);
    mt->font_size = fsz;
    mt->bold = bold;
    mt->italic = italic;
    mt->font_color = col;
    mt->align = align;
    mt->autoscale = autoscale;
    mt->percentual = percentual;
    mt->num_decimals = decimals;
    if (align == RM_ALIGN_RIGHT) {
        mt->x = box_w;
        snprintf(mt->x_expr, sizeof(mt->x_expr), "%.1f", mt->x);
    } else if (align == RM_ALIGN_CENTER) {
        mt->x = box_w * 0.5;
        snprintf(mt->x_expr, sizeof(mt->x_expr), "%.1f", mt->x);
    }
    for (int i = 0; i < mcnt && i < 4; i++) {
        ck_copy(mt->measure_names[i], sizeof(mt->measure_names[0]), mnames[i]);
    }
    mt->num_measures = mcnt > 4 ? 4 : mcnt;
    mt->dynamic_vars = mcnt > 0;
}

static void ck_emit_bar(RmSkin *sk, const char *mname, double x, double y, double w, double h, RmColor col) {
    RmMeter *mt = ck_new_meter(sk, RM_T_BAR, x, y);
    if (!mt) return;
    mt->has_w = 1; mt->w = w;
    mt->has_h = 1; mt->h = h;
    mt->bar_color = col;
    mt->has_bar_color = 1;
    mt->has_solid = 1;
    mt->solid_color = (RmColor){ 1.0, 1.0, 1.0, 0.14 };
    mt->corner_radius = (int)(h * 0.5);
    if (mname && mname[0]) {
        ck_copy(mt->measure_names[0], sizeof(mt->measure_names[0]), mname);
        mt->num_measures = 1;
    } else {
        mt->has_solid = 0;
        mt->solid_color = col;
        mt->bar_color = col;
        mt->has_bar_color = 1;
        // Full rule hack via RM_T_BAR with empty measure -> use RM_T_SHAPE rectangle
        mt->kind = RM_T_SHAPE;
        snprintf(mt->shape_specs[0], sizeof(mt->shape_specs[0]),
                 "Rectangle 0,0,%.0f,%.0f,%.1f | Fill Color %d,%d,%d,%d | StrokeWidth 0",
                 w, h, h * 0.5,
                 (int)(col.r * 255), (int)(col.g * 255), (int)(col.b * 255), (int)(col.a * 255));
        mt->num_shapes = 1;
    }
}

static void ck_parse_bar_dims(const char *arg, double def_h, double def_w, double *out_h, double *out_w, char *rest, size_t rest_sz) {
    *out_h = def_h;
    *out_w = def_w;
    if (rest && rest_sz) rest[0] = '\0';
    if (!arg || !arg[0]) return;
    char buf[128];
    ck_copy(buf, sizeof(buf), arg);
    char *t = ck_trim(buf);
    // Optional path before dimensions (e.g. fs_bar 6,200 / or fs_bar / )
    if (t[0] == '/' && rest && rest_sz) {
        char *sp = strchr(t, ' ');
        if (sp) { *sp = '\0'; ck_copy(rest, rest_sz, t); t = ck_trim(sp + 1); }
        else { ck_copy(rest, rest_sz, t); return; }
    }
    double h = 0, w = 0;
    int n = sscanf(t, " %lf , %lf", &h, &w);
    if (n >= 1 && h >= 1.0) *out_h = h;
    if (n >= 2 && w >= 10.0) *out_w = w;
}

static void ck_translate_text(RmSkin *sk, const ConkyCfg *c) {
    size_t slen = strlen(c->text);
    char *src = (char *)malloc(slen + 1);
    if (!src) return;
    /* Strip Conky backslash line continuations (\\\n and \\\r\n) */
    size_t di = 0;
    for (size_t si = 0; si < slen; si++) {
        if (c->text[si] == '\\' && (c->text[si + 1] == '\n' ||
            (c->text[si + 1] == '\r' && c->text[si + 2] == '\n'))) {
            if (c->text[si + 1] == '\r') si += 2;
            else si += 1;
            continue;
        }
        src[di++] = c->text[si];
    }
    src[di] = '\0';

    RmColor cur_col = c->default_color;
    char cur_font[96];
    ck_copy(cur_font, sizeof(cur_font), c->default_font);
    double cur_size = c->default_size;
    int cur_bold = c->default_bold;
    int cur_italic = c->default_italic;

    double y = c->pad_y;
    double content_w = c->min_w;
    char *line = src;

    while (line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        size_t llen = strlen(line);
        if (llen > 0 && line[llen - 1] == '\r') line[--llen] = '\0';

        if (line[0] == '#' || strcmp(line, "\r") == 0) {
            line = nl ? (nl + 1) : NULL;
            continue;
        }

        double cur_x = c->pad_x;
        RmAlign cur_align = RM_ALIGN_LEFT;
        char seg[RM_MAX_LONG] = "";
        const char *seg_ms[4] = { NULL, NULL, NULL, NULL };
        int seg_mc = 0;
        int seg_autoscale = 0;
        int seg_dec = 0;
        int seg_pct = 0;
        double line_h = fmax(12.0, cur_size * 1.45);
        int had_bar_only = 0;

        char *p = line;
        while (*p) {
            if (p[0] == '$' && p[1] == '{') {
                char *end = strchr(p + 2, '}');
                if (!end) { ck_append(seg, sizeof(seg), p); break; }
                char tok[256];
                size_t tl = (size_t)(end - (p + 2));
                if (tl >= sizeof(tok)) tl = sizeof(tok) - 1;
                memcpy(tok, p + 2, tl);
                tok[tl] = '\0';
                p = end + 1;

                char *arg = tok;
                while (*arg && *arg != ' ' && *arg != '\t') arg++;
                if (*arg) { *arg++ = '\0'; arg = ck_trim(arg); }
                char *name = ck_trim(tok);

                // Style / layout directives flush current text segment first
                if (strcasecmp(name, "color") == 0 || (strncasecmp(name, "color", 5) == 0 && name[5] >= '0' && name[5] <= '9')) {
                    if (seg[0]) {
                        ck_emit_text(sk, seg, seg_ms, seg_mc, cur_x, y, cur_font, cur_size,
                                     cur_bold, cur_italic, cur_col, cur_align, content_w - c->pad_x, seg_autoscale, seg_dec, seg_pct);
                        if (cur_align == RM_ALIGN_LEFT) cur_x += (double)strlen(seg) * cur_size * 0.56;
                    }
                    seg[0] = '\0'; seg_mc = 0; seg_autoscale = 0; seg_dec = 0; seg_pct = 0;
                    if (name[5] >= '0' && name[5] <= '9') cur_col = c->palette[name[5] - '0'];
                    else if (arg[0]) ck_parse_color(arg, &cur_col);
                    else cur_col = c->default_color;
                } else if (strcasecmp(name, "font") == 0) {
                    if (seg[0]) {
                        ck_emit_text(sk, seg, seg_ms, seg_mc, cur_x, y, cur_font, cur_size,
                                     cur_bold, cur_italic, cur_col, cur_align, content_w - c->pad_x, seg_autoscale, seg_dec, seg_pct);
                        if (cur_align == RM_ALIGN_LEFT) cur_x += (double)strlen(seg) * cur_size * 0.56;
                    }
                    seg[0] = '\0'; seg_mc = 0; seg_autoscale = 0; seg_dec = 0; seg_pct = 0;
                    if (arg[0]) ck_parse_font_full(arg, cur_font, sizeof(cur_font), &cur_size, &cur_bold, &cur_italic);
                    else { ck_copy(cur_font, sizeof(cur_font), c->default_font); cur_size = c->default_size; cur_bold = c->default_bold; cur_italic = c->default_italic; }
                    line_h = fmax(line_h, cur_size * 1.45);
                } else if (strcasecmp(name, "alignr") == 0) {
                    ck_emit_text(sk, seg, seg_ms, seg_mc, cur_x, y, cur_font, cur_size,
                                 cur_bold, cur_italic, cur_col, cur_align, content_w - c->pad_x, seg_autoscale, seg_dec, seg_pct);
                    seg[0] = '\0'; seg_mc = 0; seg_autoscale = 0; seg_dec = 0; seg_pct = 0;
                    cur_align = RM_ALIGN_RIGHT;
                } else if (strcasecmp(name, "alignc") == 0) {
                    ck_emit_text(sk, seg, seg_ms, seg_mc, cur_x, y, cur_font, cur_size,
                                 cur_bold, cur_italic, cur_col, cur_align, content_w - c->pad_x, seg_autoscale, seg_dec, seg_pct);
                    seg[0] = '\0'; seg_mc = 0; seg_autoscale = 0; seg_dec = 0; seg_pct = 0;
                    cur_align = RM_ALIGN_CENTER;
                } else if (strcasecmp(name, "goto") == 0) {
                    ck_emit_text(sk, seg, seg_ms, seg_mc, cur_x, y, cur_font, cur_size,
                                 cur_bold, cur_italic, cur_col, cur_align, content_w - c->pad_x, seg_autoscale, seg_dec, seg_pct);
                    seg[0] = '\0'; seg_mc = 0; seg_autoscale = 0; seg_dec = 0; seg_pct = 0;
                    cur_x = c->pad_x + strtod(arg, NULL);
                    cur_align = RM_ALIGN_LEFT;
                } else if (strcasecmp(name, "voffset") == 0) {
                    double dv = strtod(arg, NULL);
                    if (dv < -4.0) dv = -4.0;
                    y = fmax(c->pad_y, y + dv);
                } else if (strcasecmp(name, "offset") == 0) {
                    cur_x += strtod(arg, NULL);
                } else if (strcasecmp(name, "hr") == 0) {
                    double h = arg[0] ? strtod(arg, NULL) : 1.0;
                    if (h < 1.0) h = 1.0;
                    y += 4.0;
                    ck_emit_bar(sk, NULL, c->pad_x, y + line_h * 0.25, content_w - c->pad_x * 2.0, h,
                                (RmColor){ cur_col.r, cur_col.g, cur_col.b, cur_col.a * 0.35 });
                    had_bar_only = 1;
                } else if (strcasecmp(name, "cpubar") == 0 || strcasecmp(name, "membar") == 0 ||
                           strcasecmp(name, "swapbar") == 0 || strcasecmp(name, "fs_bar") == 0 ||
                           strcasecmp(name, "battery_bar") == 0) {
                    ck_emit_text(sk, seg, seg_ms, seg_mc, cur_x, y, cur_font, cur_size,
                                 cur_bold, cur_italic, cur_col, cur_align, content_w - c->pad_x, seg_autoscale, seg_dec, seg_pct);
                    seg[0] = '\0'; seg_mc = 0; seg_autoscale = 0; seg_dec = 0; seg_pct = 0;
                    double bh = 6.0, bw = content_w - c->pad_x * 2.0;
                    char mp[128] = "/";
                    ck_parse_bar_dims(arg, bh, bw, &bh, &bw, mp, sizeof(mp));
                    RmMeasureKind mk = RM_M_CPU;
                    if (strcasecmp(name, "membar") == 0) mk = RM_M_RAM;
                    else if (strcasecmp(name, "swapbar") == 0) mk = RM_M_SWAP;
                    else if (strcasecmp(name, "fs_bar") == 0) mk = RM_M_DISK;
                    else if (strcasecmp(name, "battery_bar") == 0) mk = RM_M_BATTERY;
                    const char *mn = ck_add_measure(sk, mk, mp, 0, 0, (mk == RM_M_DISK));
                    ck_emit_bar(sk, mn, cur_x, y + (line_h - bh) * 0.5, bw, bh, cur_col);
                    had_bar_only = 1;
                } else if (strcasecmp(name, "image") == 0) {
                    /* Support ${image path -p x,y -s WxH} cleanly inside skin directory */
                    char ipath[RM_MAX_LONG] = "";
                    double ix = cur_x, iy = y, iw = 0.0, ih = 0.0;
                    char tmpa[256];
                    ck_copy(tmpa, sizeof(tmpa), arg);
                    char *sp = NULL;
                    char *first = strtok_r(tmpa, " \t", &sp);
                    if (first && first[0] && strstr(first, "..") == NULL) {
                        if (first[0] == '~' && first[1] == '/') {
                            const char *home = getenv("HOME");
                            if (home && home[0]) snprintf(ipath, sizeof(ipath), "%s%s", home, first + 1);
                        } else {
                            rm_resolve_path(sk->skin_dir, first, ipath, sizeof(ipath));
                        }
                        char *tok = NULL;
                        while ((tok = strtok_r(NULL, " \t", &sp)) != NULL) {
                            if (strcmp(tok, "-p") == 0) {
                                char *pv = strtok_r(NULL, " \t", &sp);
                                if (pv) { ix = strtod(pv, NULL); const char *cm = strchr(pv, ','); if (cm) iy = strtod(cm + 1, NULL); }
                            } else if (strcmp(tok, "-s") == 0) {
                                char *sv = strtok_r(NULL, " \t", &sp);
                                if (sv) { iw = strtod(sv, NULL); const char *xm = strpbrk(sv, "xX"); if (xm) ih = strtod(xm + 1, NULL); }
                            }
                        }
                        if (ipath[0] && sk->num_meters < RM_MAX_METERS) {
                            RmMeter *im = ck_new_meter(sk, RM_T_IMAGE, ix, iy);
                            if (im) {
                                ck_copy(im->image_path, sizeof(im->image_path), ipath);
                                if (iw > 0.0) { im->w = iw; im->has_w = 1; }
                                if (ih > 0.0) { im->h = ih; im->has_h = 1; }
                                im->image_alpha = 1.0;
                                content_w = fmax(content_w, ix + iw + c->pad_x);
                            }
                        }
                    }
                } else if (strncasecmp(name, "exec", 4) == 0 || strncasecmp(name, "texec", 5) == 0) {
                    ck_add_unsup(sk, "Conky ${exec*} blocked (sandboxed)");
                    ck_append(seg, sizeof(seg), "[sandboxed]");
                } else {
                    // Telemetry tokens mapped to live RmMeasure bindings (%1..%4)
                    const char *mn = NULL;
                    if (strcasecmp(name, "time") == 0) {
                        mn = ck_add_measure(sk, RM_M_TIME, arg[0] ? arg : "%H:%M", 0, 0, 0);
                    } else if (strcasecmp(name, "cpu") == 0) {
                        int ci = 0;
                        if (strncasecmp(arg, "cpu", 3) == 0) ci = atoi(arg + 3);
                        mn = ck_add_measure(sk, RM_M_CPU, NULL, ci, 0, 0);
                    } else if (strcasecmp(name, "mem") == 0) {
                        mn = ck_add_measure(sk, RM_M_RAM, NULL, 0, 0, 0); seg_autoscale = 1; seg_dec = 1;
                    } else if (strcasecmp(name, "memmax") == 0) {
                        mn = ck_add_measure(sk, RM_M_RAM, NULL, 0, 1, 0); seg_autoscale = 1; seg_dec = 1;
                    } else if (strcasecmp(name, "memperc") == 0) {
                        mn = ck_add_measure(sk, RM_M_RAM, NULL, 0, 0, 0); seg_pct = 1;
                    } else if (strcasecmp(name, "swap") == 0) {
                        mn = ck_add_measure(sk, RM_M_SWAP, NULL, 0, 0, 0); seg_autoscale = 1; seg_dec = 1;
                    } else if (strcasecmp(name, "swapmax") == 0) {
                        mn = ck_add_measure(sk, RM_M_SWAP, NULL, 0, 1, 0); seg_autoscale = 1; seg_dec = 1;
                    } else if (strcasecmp(name, "swapperc") == 0) {
                        mn = ck_add_measure(sk, RM_M_SWAP, NULL, 0, 0, 0); seg_pct = 1;
                    } else if (strcasecmp(name, "fs_used") == 0) {
                        mn = ck_add_measure(sk, RM_M_DISK, arg[0] ? arg : "/", 0, 0, 1); seg_autoscale = 1; seg_dec = 1;
                    } else if (strcasecmp(name, "fs_free") == 0) {
                        mn = ck_add_measure(sk, RM_M_DISK, arg[0] ? arg : "/", 0, 0, 0); seg_autoscale = 1; seg_dec = 1;
                    } else if (strcasecmp(name, "fs_size") == 0) {
                        mn = ck_add_measure(sk, RM_M_DISK, arg[0] ? arg : "/", 0, 1, 0); seg_autoscale = 1; seg_dec = 1;
                    } else if (strcasecmp(name, "fs_used_perc") == 0) {
                        mn = ck_add_measure(sk, RM_M_DISK, arg[0] ? arg : "/", 0, 0, 1); seg_pct = 1;
                    } else if (strcasecmp(name, "uptime") == 0 || strcasecmp(name, "uptime_short") == 0) {
                        mn = ck_add_measure(sk, RM_M_UPTIME, NULL, 0, 0, 0);
                    } else if (strcasecmp(name, "downspeed") == 0 || strcasecmp(name, "downspeedf") == 0) {
                        mn = ck_add_measure(sk, RM_M_NET_IN, NULL, 0, 0, 0); seg_autoscale = 1; seg_dec = 1;
                    } else if (strcasecmp(name, "upspeed") == 0 || strcasecmp(name, "upspeedf") == 0) {
                        mn = ck_add_measure(sk, RM_M_NET_OUT, NULL, 0, 0, 0); seg_autoscale = 1; seg_dec = 1;
                    } else if (strcasecmp(name, "battery_percent") == 0) {
                        mn = ck_add_measure(sk, RM_M_BATTERY, NULL, 0, 0, 0);
                    } else if (strcasecmp(name, "acpitemp") == 0 || strcasecmp(name, "hwmon") == 0) {
                        mn = ck_add_measure(sk, RM_M_HWMON, NULL, 0, 0, 0);
                    } else if (strcasecmp(name, "nodename") == 0) {
                        mn = ck_add_measure(sk, RM_M_SYSINFO, "COMPUTER_NAME", 0, 0, 0);
                    } else if (strcasecmp(name, "kernel") == 0 || strcasecmp(name, "sysname") == 0 || strcasecmp(name, "machine") == 0) {
                        mn = ck_add_measure(sk, RM_M_SYSINFO, "OS_VERSION", 0, 0, 0);
                    } else if (strcasecmp(name, "top") == 0 || strcasecmp(name, "top_mem") == 0) {
                        int by_mem = (strcasecmp(name, "top_mem") == 0);
                        char fword[32] = "name";
                        int tidx = 1;
                        if (arg[0]) sscanf(arg, "%31s %d", fword, &tidx);
                        if (tidx < 1) tidx = 1;
                        if (tidx > RM_MAX_TOP) tidx = RM_MAX_TOP;
                        int field = 0;
                        if (strcasecmp(fword, "cpu") == 0) field = 1;
                        else if (strcasecmp(fword, "mem") == 0) field = 2;
                        else if (strcasecmp(fword, "pid") == 0) field = 3;
                        mn = ck_add_measure(sk, RM_M_TOP, NULL, 0, 0, 0);
                        if (mn && sk->num_measures > 0) {
                            RmMeasure *tm = &sk->measures[sk->num_measures - 1];
                            tm->top_by_mem = by_mem;
                            tm->top_index = tidx;
                            tm->top_field = field;
                        }
                    } else {
                        char note[96];
                        snprintf(note, sizeof(note), "Conky ${%s}", name);
                        ck_add_unsup(sk, note);
                    }
                    if (mn && seg_mc < 4) {
                        seg_ms[seg_mc++] = mn;
                        char ph[8];
                        snprintf(ph, sizeof(ph), "%%%d", seg_mc);
                        ck_append(seg, sizeof(seg), ph);
                    }
                }
            } else if (p[0] == '$' && isalpha((unsigned char)p[1])) {
                /* Bare Conky variable like $mem, $memmax, $cpu, $uptime, $kernel */
                char name[64];
                size_t ni = 0;
                p++;
                while ((isalnum((unsigned char)*p) || *p == '_') && ni + 1 < sizeof(name))
                    name[ni++] = *p++;
                name[ni] = '\0';
                const char *mn = NULL;
                if (strcasecmp(name, "mem") == 0) { mn = ck_add_measure(sk, RM_M_RAM, NULL, 0, 0, 0); seg_autoscale = 1; }
                else if (strcasecmp(name, "memmax") == 0) { mn = ck_add_measure(sk, RM_M_RAM, NULL, 0, 1, 0); seg_autoscale = 1; }
                else if (strcasecmp(name, "memperc") == 0) { mn = ck_add_measure(sk, RM_M_RAM, NULL, 0, 0, 1); seg_pct = 1; }
                else if (strcasecmp(name, "cpu") == 0) { mn = ck_add_measure(sk, RM_M_CPU, NULL, 0, 0, 0); }
                else if (strcasecmp(name, "uptime") == 0 || strcasecmp(name, "uptime_short") == 0) { mn = ck_add_measure(sk, RM_M_UPTIME, NULL, 0, 0, 0); }
                else if (strcasecmp(name, "nodename") == 0) { mn = ck_add_measure(sk, RM_M_SYSINFO, "HOSTNAME", 0, 0, 0); }
                else if (strcasecmp(name, "kernel") == 0) { mn = ck_add_measure(sk, RM_M_SYSINFO, "KERNEL", 0, 0, 0); }
                else if (strcasecmp(name, "sysname") == 0) { mn = ck_add_measure(sk, RM_M_SYSINFO, "SYSNAME", 0, 0, 0); }
                else if (strcasecmp(name, "machine") == 0) { mn = ck_add_measure(sk, RM_M_SYSINFO, "MACHINE", 0, 0, 0); }
                if (mn && seg_mc < 4) {
                    seg_ms[seg_mc++] = mn;
                    char ph[8];
                    snprintf(ph, sizeof(ph), "%%%d", seg_mc);
                    ck_append(seg, sizeof(seg), ph);
                } else {
                    ck_append_ch(seg, sizeof(seg), '$');
                    ck_append(seg, sizeof(seg), name);
                }
            } else {
                ck_append_ch(seg, sizeof(seg), *p++);
            }
        }

        if (seg[0]) {
            ck_emit_text(sk, seg, seg_ms, seg_mc, cur_x, y, cur_font, cur_size,
                         cur_bold, cur_italic, cur_col, cur_align, content_w - c->pad_x, seg_autoscale, seg_dec, seg_pct);
            y += line_h;
        } else if (had_bar_only) {
            y += line_h * 0.85;
        } else {
            y += line_h * 0.55;
        }

        line = nl ? (nl + 1) : NULL;
    }

    sk->canvas_w = fmax(content_w, 120.0);
    sk->canvas_h = fmax(fmax(y + c->pad_y, c->min_h), 60.0);
    if (!c->transparent || c->has_bg) {
        /* Insert a clean rounded background card meter first (shifted under all content) */
        if (sk->num_meters < RM_MAX_METERS) {
            memmove(&sk->meters[1], &sk->meters[0], (size_t)sk->num_meters * sizeof(RmMeter));
            sk->num_meters++;
            RmMeter *bg = &sk->meters[0];
            memset(bg, 0, sizeof(*bg));
            ck_copy(bg->name, sizeof(bg->name), "CkBg");
            bg->kind = RM_T_SHAPE;
            bg->has_x = 1; bg->has_y = 1;
            snprintf(bg->x_expr, sizeof(bg->x_expr), "0");
            snprintf(bg->y_expr, sizeof(bg->y_expr), "0");
            bg->image_alpha = 1.0;
            snprintf(bg->shape_specs[0], sizeof(bg->shape_specs[0]),
                     "Rectangle 0,0,%.0f,%.0f,10 | Fill Color %d,%d,%d,%d | StrokeWidth 1 | Stroke Color 255,255,255,24",
                     sk->canvas_w, sk->canvas_h,
                     (int)(c->bg_color.r * 255), (int)(c->bg_color.g * 255),
                     (int)(c->bg_color.b * 255), (int)(c->bg_color.a * 255));
            bg->num_shapes = 1;
        }
        sk->bg_mode = 1;
    } else {
        sk->bg_mode = 1;
    }
    free(src);
}

int conky_load_skin(const char *path, int screen_w, int screen_h, RmSkin *out) {
    (void)screen_w; (void)screen_h;
    if (!path || !out) return -1;
    struct stat st;
    if (ck_stat(path, &st) != 0) return -1;
    size_t len = 0;
    char *src = ck_read_file(path, &len);
    if (!src) return -1;

    ConkyCfg cfg;
    ck_init_cfg(&cfg);
    int is_lua = (ck_has_substr_ci(src, "conky.config") || ck_has_substr_ci(src, "conky.text"));
    int rc = is_lua ? ck_parse_lua_cfg(src, &cfg) : ck_parse_legacy_cfg(src, &cfg);
    free(src);
    if (rc != 0) return -1;

    memset(out, 0, sizeof(*out));
    size_t pn = 0;
    for (size_t i = 0; path[i] && pn + 1 < sizeof(out->skin_path); i++)
        out->skin_path[pn++] = (path[i] == '\\') ? '/' : path[i];
    out->skin_path[pn] = '\0';
    out->mtime = st.st_mtime;
    out->update_ms = cfg.update_ms;

    const char *slash = strrchr(out->skin_path, '/');
    if (slash) {
        size_t dn = (size_t)(slash - out->skin_path);
        if (dn >= sizeof(out->skin_dir)) dn = sizeof(out->skin_dir) - 1;
        memcpy(out->skin_dir, out->skin_path, dn);
        out->skin_dir[dn] = '\0';
        ck_copy(out->meta_name, sizeof(out->meta_name), slash + 1);
    } else {
        ck_copy(out->skin_dir, sizeof(out->skin_dir), ".");
        ck_copy(out->meta_name, sizeof(out->meta_name), out->skin_path);
    }
    ck_copy(out->meta_author, sizeof(out->meta_author), "Conky");
    ck_copy(out->meta_info, sizeof(out->meta_info), "Imported Conky widget (sandboxed).");

    ck_translate_text(out, &cfg);
    if (cfg.lua_load[0] && cfg.lua_hook[0]) {
        /* Support Conky space-separated multiple Lua files (e.g. "settings.lua start.lua"). */
        char list[RM_MAX_LONG];
        ck_copy(list, sizeof(list), cfg.lua_load);
        out->conky_lua_script[0] = '\0';
        char *sp = NULL;
        for (char *tok = strtok_r(list, " \t", &sp); tok; tok = strtok_r(NULL, " \t", &sp)) {
            if (!tok[0] || strstr(tok, "..") != NULL) continue;
            char resolved[RM_MAX_LONG];
            rm_resolve_path(out->skin_dir, tok, resolved, sizeof(resolved));
            if (out->conky_lua_script[0]) ck_append(out->conky_lua_script, sizeof(out->conky_lua_script), "|");
            ck_append(out->conky_lua_script, sizeof(out->conky_lua_script), resolved);
        }
        ck_copy(out->conky_lua_hook, sizeof(out->conky_lua_hook), cfg.lua_hook);
    }
    return 0;
}
