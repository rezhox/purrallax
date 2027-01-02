// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include "rainmeter_ini.h"
#include "conky_ini.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define strcasecmp  _stricmp
#define strncasecmp _strnicmp
#define strtok_r    strtok_s
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
static char *purr_strcasestr_impl(const char *hay, const char *ndl) {
    if (!hay || !ndl) return NULL;
    size_t nl = strlen(ndl);
    if (!nl) return (char *)hay;
    for (const char *p = hay; *p; p++) {
        if (_strnicmp(p, ndl, nl) == 0) return (char *)p;
    }
    return NULL;
}
#define strcasestr purr_strcasestr_impl
#define localtime_r(t, out) localtime_s((out), (t))
static FILE *rm_fopen_utf8(const char *path, const char *mode) {
    wchar_t wp[1024], wm[16];
    if (!path || !mode) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, 1024) <= 0) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, mode, -1, wm, 16) <= 0) return NULL;
    return _wfopen(wp, wm);
}
static int rm_stat_utf8(const char *path, struct stat *st) {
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
#define rm_is_dir_mode(m) (((m) & _S_IFDIR) != 0)
#else
#include <glib.h>
#include <strings.h>
#include <sys/statvfs.h>
#define rm_fopen_utf8 fopen
#define rm_stat_utf8  stat
#define rm_is_dir_mode(m) S_ISDIR(m)
#endif

static char *trim_ws(char *s) {
    while (*s && (unsigned char)*s <= ' ') s++;
    size_t n = strlen(s);
    while (n > 0 && (unsigned char)s[n - 1] <= ' ') s[--n] = '\0';
    return s;
}

static void copy_str(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= dst_sz) n = dst_sz - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void add_unsupported(RmSkin *skin, const char *msg) {
    if (skin->num_unsupported >= RM_MAX_UNSUP) return;
    for (int i = 0; i < skin->num_unsupported; i++) {
        if (strcasecmp(skin->unsupported[i], msg) == 0) return;
    }
    copy_str(skin->unsupported[skin->num_unsupported++], sizeof(skin->unsupported[0]), msg);
}

static void set_var(RmSkin *skin, const char *key, const char *val) {
    for (int i = 0; i < skin->num_vars; i++) {
        if (strcasecmp(skin->vars[i].key, key) == 0) {
            copy_str(skin->vars[i].val, sizeof(skin->vars[i].val), val);
            return;
        }
    }
    if (skin->num_vars < RM_MAX_VARS) {
        copy_str(skin->vars[skin->num_vars].key, sizeof(skin->vars[0].key), key);
        copy_str(skin->vars[skin->num_vars].val, sizeof(skin->vars[0].val), val);
        skin->num_vars++;
    }
}

void rm_set_var(RmSkin *skin, const char *key, const char *val) {
    if (skin && key && val) set_var(skin, key, val);
}

static RmStyle *find_style(RmSkin *skin, const char *name) {
    for (int i = 0; i < skin->num_styles; i++) {
        if (strcasecmp(skin->styles[i].name, name) == 0) return &skin->styles[i];
    }
    return NULL;
}

static void record_style_kv(RmSkin *skin, const char *sec, const char *key, const char *val) {
    if (!sec || !sec[0] || strcasecmp(sec, "Variables") == 0 ||
        strcasecmp(sec, "Rainmeter") == 0 || strcasecmp(sec, "Metadata") == 0) return;
    RmStyle *st = find_style(skin, sec);
    if (!st) {
        if (skin->num_styles >= RM_MAX_STYLES) return;
        st = &skin->styles[skin->num_styles++];
        memset(st, 0, sizeof(*st));
        copy_str(st->name, sizeof(st->name), sec);
    }
    if (st->num_kvs < RM_MAX_STYLE_KVS) {
        copy_str(st->kvs[st->num_kvs].key, sizeof(st->kvs[0].key), key);
        copy_str(st->kvs[st->num_kvs].val, sizeof(st->kvs[0].val), val);
        st->num_kvs++;
    }
}

static size_t encode_utf8(uint32_t cp, char *out) {
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    } else if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    } else if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    } else if (cp <= 0x10FFFF) {
        out[0] = (char)(0xF0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        return 4;
    }
    return 0;
}

// Decode Rainmeter Unicode escapes like [\x00B0] / [\X00B0] / [\x2665] / [\xB0] to UTF-8.
void rm_decode_escapes(char *s, size_t sz) {
    if (!s || sz == 0 || !strchr(s, '\\')) return;
    char out[RM_MAX_LONG];
    size_t o = 0;
    for (size_t i = 0; s[i] && o + 4 < sizeof(out); ) {
        if (s[i] == '[' && s[i + 1] == '\\' && (s[i + 2] == 'x' || s[i + 2] == 'X')) {
            size_t j = i + 3;
            uint32_t cp = 0;
            int digits = 0;
            while (digits < 6 && isxdigit((unsigned char)s[j])) {
                char c = s[j];
                uint32_t hv = (c >= '0' && c <= '9') ? (uint32_t)(c - '0')
                            : (c >= 'a' && c <= 'f') ? (uint32_t)(c - 'a' + 10)
                            : (uint32_t)(c - 'A' + 10);
                cp = (cp << 4) | hv;
                digits++;
                j++;
            }
            if (digits >= 2 && s[j] == ']') {
                o += encode_utf8(cp, out + o);
                i = j + 1;
                continue;
            }
        }
        out[o++] = s[i++];
    }
    out[o] = '\0';
    copy_str(s, sz, out);
}

static const char *get_var(const RmSkin *skin, const char *key) {
    for (int i = 0; i < skin->num_vars; i++) {
        if (strcasecmp(skin->vars[i].key, key) == 0) return skin->vars[i].val;
    }
    return NULL;
}

// Convert UTF-8 or UTF-16LE/BE (common in Windows Rainmeter .ini files) to UTF-8.
static char *read_file_utf8(const char *path, size_t *out_len) {
    FILE *fp = rm_fopen_utf8(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    if (sz < 0 || sz > 2 * 1024 * 1024) { fclose(fp); return NULL; }
    fseek(fp, 0, SEEK_SET);
    uint8_t *raw = (uint8_t *)malloc((size_t)sz + 2);
    if (!raw) { fclose(fp); return NULL; }
    size_t nr = fread(raw, 1, (size_t)sz, fp);
    fclose(fp);
    raw[nr] = 0;
    raw[nr + 1] = 0;

    if (nr >= 2 && ((raw[0] == 0xFF && raw[1] == 0xFE) || (raw[0] == 0xFE && raw[1] == 0xFF))) {
        int le = (raw[0] == 0xFF);
        char *utf8 = (char *)malloc(nr * 3 + 1);
        if (!utf8) { free(raw); return NULL; }
        size_t o = 0;
        for (size_t i = 2; i + 1 < nr; i += 2) {
            uint32_t cp = le
                ? ((uint32_t)raw[i] | ((uint32_t)raw[i + 1] << 8))
                : (((uint32_t)raw[i] << 8) | (uint32_t)raw[i + 1]);
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 3 < nr) {
                uint32_t lo = le
                    ? ((uint32_t)raw[i + 2] | ((uint32_t)raw[i + 3] << 8))
                    : (((uint32_t)raw[i + 2] << 8) | (uint32_t)raw[i + 3]);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                    i += 2;
                }
            }
            if (cp < 0x80) {
                utf8[o++] = (char)cp;
            } else if (cp < 0x800) {
                utf8[o++] = (char)(0xC0 | (cp >> 6));
                utf8[o++] = (char)(0x80 | (cp & 0x3F));
            } else if (cp < 0x10000) {
                utf8[o++] = (char)(0xE0 | (cp >> 12));
                utf8[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                utf8[o++] = (char)(0x80 | (cp & 0x3F));
            } else {
                utf8[o++] = (char)(0xF0 | (cp >> 18));
                utf8[o++] = (char)(0x80 | ((cp >> 12) & 0x3F));
                utf8[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                utf8[o++] = (char)(0x80 | (cp & 0x3F));
            }
        }
        utf8[o] = '\0';
        free(raw);
        if (out_len) *out_len = o;
        return utf8;
    }

    // Strip UTF-8 BOM if present
    if (nr >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) {
        memmove(raw, raw + 3, nr - 3);
        nr -= 3;
        raw[nr] = 0;
    }
    /* Validate UTF-8; if invalid (e.g. legacy Windows-1252 Rainmeter skins using 0xB0 '°'
     * or 0x95 '•'), transcode CP1252 bytes cleanly to UTF-8 so Pango never emits warnings. */
    int bad_utf8 = 0;
    for (size_t i = 0; i < nr; ) {
        unsigned char c = raw[i];
        if (c < 0x80) { i++; continue; }
        size_t need = 0;
        if ((c & 0xE0) == 0xC0 && c >= 0xC2) need = 1;
        else if ((c & 0xF0) == 0xE0) need = 2;
        else if ((c & 0xF8) == 0xF0 && c <= 0xF4) need = 3;
        else { bad_utf8 = 1; break; }
        if (i + need >= nr) { bad_utf8 = 1; break; }
        for (size_t k = 1; k <= need; k++) {
            if ((raw[i + k] & 0xC0) != 0x80) { bad_utf8 = 1; break; }
        }
        if (bad_utf8) break;
        i += need + 1;
    }
    if (bad_utf8) {
        static const uint16_t cp1252[32] = {
            0x20AC,0x0081,0x201A,0x0192,0x201E,0x2026,0x2020,0x2021,
            0x02C6,0x2030,0x0160,0x2039,0x0152,0x008D,0x017D,0x008F,
            0x0090,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,
            0x02DC,0x2122,0x0161,0x203A,0x0153,0x009D,0x017E,0x0178
        };
        char *utf8 = (char *)malloc(nr * 3 + 1);
        if (utf8) {
            size_t o = 0;
            for (size_t i = 0; i < nr; i++) {
                unsigned char c = raw[i];
                uint32_t cp = (c >= 0x80 && c <= 0x9F) ? cp1252[c - 0x80] : c;
                o += encode_utf8(cp, utf8 + o);
            }
            utf8[o] = '\0';
            free(raw);
            if (out_len) *out_len = o;
            return utf8;
        }
    }
    if (out_len) *out_len = nr;
    return (char *)raw;
}

static void expand_vars(const RmSkin *skin, const char *in, char *out, size_t out_sz) {
    char tmp[1024];
    copy_str(tmp, sizeof(tmp), in);
    for (int pass = 0; pass < 4; pass++) {
        size_t o = 0;
        int changed = 0;
        for (size_t i = 0; tmp[i] && o + 1 < out_sz; ) {
            if (tmp[i] == '#') {
                const char *end = strchr(tmp + i + 1, '#');
                if (end && end > tmp + i + 1 && (size_t)(end - (tmp + i + 1)) < 64) {
                    char k[64];
                    size_t kn = (size_t)(end - (tmp + i + 1));
                    memcpy(k, tmp + i + 1, kn);
                    k[kn] = '\0';
                    if (strcasecmp(k, "CRLF") == 0) {
                        if (o + 1 < out_sz) out[o++] = '\n';
                        i = (size_t)(end - tmp) + 1;
                        changed = 1;
                        continue;
                    }
                    const char *v = get_var(skin, k);
                    if (v) {
                        size_t vn = strlen(v);
                        if (o + vn >= out_sz) vn = out_sz - 1 - o;
                        memcpy(out + o, v, vn);
                        o += vn;
                        i = (size_t)(end - tmp) + 1;
                        changed = 1;
                        continue;
                    }
                }
            }
            out[o++] = tmp[i++];
        }
        out[o] = '\0';
        if (!changed) break;
        copy_str(tmp, sizeof(tmp), out);
    }
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int rm_parse_color(const char *s, RmColor *out) {
    if (!s || !out) return -1;
    while (*s && (unsigned char)*s <= ' ') s++;
    if (!*s) return -1;

    // Comma-separated: R,G,B[,A]
    if (strchr(s, ',')) {
        int r = 255, g = 255, b = 255, a = 255;
        int n = sscanf(s, " %d , %d , %d , %d", &r, &g, &b, &a);
        if (n >= 3) {
            if (r < 0) r = 0;
            if (r > 255) r = 255;
            if (g < 0) g = 0;
            if (g > 255) g = 255;
            if (b < 0) b = 0;
            if (b > 255) b = 255;
            if (n < 4) a = 255;
            if (a < 0) a = 0;
            if (a > 255) a = 255;
            out->r = r / 255.0;
            out->g = g / 255.0;
            out->b = b / 255.0;
            out->a = a / 255.0;
            return 0;
        }
    }

    // Hex: RRGGBB or RRGGBBAA (optional leading #)
    if (*s == '#') s++;
    size_t len = strlen(s);
    if (len >= 6) {
        int h[8];
        int cnt = (len >= 8) ? 8 : 6;
        for (int i = 0; i < cnt; i++) {
            h[i] = hex_val(s[i]);
            if (h[i] < 0) return -1;
        }
        out->r = ((h[0] << 4) | h[1]) / 255.0;
        out->g = ((h[2] << 4) | h[3]) / 255.0;
        out->b = ((h[4] << 4) | h[5]) / 255.0;
        out->a = (cnt == 8) ? (((h[6] << 4) | h[7]) / 255.0) : 1.0;
        return 0;
    }
    return -1;
}

void rm_format_bytes(double bytes, int decimals, char *buf, size_t len) {
    const char *units[] = { "B", "KB", "MB", "GB", "TB" };
    int u = 0;
    double v = bytes < 0 ? 0 : bytes;
    while (v >= 1024.0 && u < 4) { v /= 1024.0; u++; }
    if (decimals < 0) decimals = 0;
    if (decimals > 2) decimals = 2;
    snprintf(buf, len, "%.*f %s", decimals, v, units[u]);
}

static RmMeasure *find_measure(RmSkin *skin, const char *name) {
    for (int i = 0; i < skin->num_measures; i++) {
        if (strcasecmp(skin->measures[i].name, name) == 0) return &skin->measures[i];
    }
    return NULL;
}

static const RmMeasure *find_measure_const(const RmSkin *skin, const char *name) {
    for (int i = 0; i < skin->num_measures; i++) {
        if (strcasecmp(skin->measures[i].name, name) == 0) return &skin->measures[i];
    }
    return NULL;
}

static RmMeter *find_meter(RmSkin *skin, const char *name) {
    for (int i = 0; i < skin->num_meters; i++) {
        if (strcasecmp(skin->meters[i].name, name) == 0) return &skin->meters[i];
    }
    return NULL;
}

// Safe recursive-descent arithmetic evaluator for Rainmeter Calc formulas and Meter X/Y/W/H.
typedef struct {
    const char *p;
    const RmSkin *skin;
} ExprCtx;

static double expr_add(ExprCtx *c);

static void expr_ws(ExprCtx *c) {
    while (*c->p && (unsigned char)*c->p <= ' ') c->p++;
}

static double expr_ternary(ExprCtx *c);

static double expr_primary(ExprCtx *c) {
    expr_ws(c);
    if (*c->p == '(') {
        c->p++;
        double v = expr_ternary(c);
        expr_ws(c);
        if (*c->p == ')') c->p++;
        return v;
    }
    if (*c->p == '-') { c->p++; return -expr_primary(c); }
    if (*c->p == '+') { c->p++; return expr_primary(c); }
    if (*c->p == '!') { c->p++; return expr_primary(c) == 0.0 ? 1.0 : 0.0; }
    if (isdigit((unsigned char)*c->p) || *c->p == '.') {
        char *end = NULL;
        double v = strtod(c->p, &end);
        if (end && end > c->p) { c->p = end; return v; }
    }
    if (isalpha((unsigned char)*c->p) || *c->p == '_') {
        char name[64];
        size_t n = 0;
        while ((isalnum((unsigned char)*c->p) || *c->p == '_') && n + 1 < sizeof(name))
            name[n++] = *c->p++;
        name[n] = '\0';
        expr_ws(c);
        // Math functions used in Rainmeter Calc formulas (Trunc, Floor, Ceil, Round, Abs, Min, Max, Log, Sqrt, Sin, Cos, Tan, Clamp)
        if (*c->p == '(') {
            c->p++;
            double arg1 = expr_ternary(c);
            double arg2 = 0.0, arg3 = 0.0;
            int has2 = 0, has3 = 0;
            expr_ws(c);
            if (*c->p == ',') { c->p++; arg2 = expr_ternary(c); has2 = 1; expr_ws(c); }
            if (*c->p == ',') { c->p++; arg3 = expr_ternary(c); has3 = 1; expr_ws(c); }
            if (*c->p == ')') c->p++;
            if (strcasecmp(name, "Trunc") == 0) return trunc(arg1);
            if (strcasecmp(name, "Floor") == 0) return floor(arg1);
            if (strcasecmp(name, "Ceil") == 0) return ceil(arg1);
            if (strcasecmp(name, "Round") == 0) return has2 ? (round(arg1 * pow(10.0, arg2)) / pow(10.0, arg2)) : round(arg1);
            if (strcasecmp(name, "Abs") == 0) return fabs(arg1);
            if (strcasecmp(name, "Sqrt") == 0) return arg1 > 0.0 ? sqrt(arg1) : 0.0;
            if (strcasecmp(name, "Log") == 0) return arg1 > 0.0 ? log(arg1) : 0.0;
            if (strcasecmp(name, "Log10") == 0) return arg1 > 0.0 ? log10(arg1) : 0.0;
            if (strcasecmp(name, "Sin") == 0) return sin(arg1);
            if (strcasecmp(name, "Cos") == 0) return cos(arg1);
            if (strcasecmp(name, "Tan") == 0) return tan(arg1);
            if (strcasecmp(name, "Clamp") == 0 && has3) return arg1 < arg2 ? arg2 : (arg1 > arg3 ? arg3 : arg1);
            if (strcasecmp(name, "Min") == 0 && has2) return arg1 < arg2 ? arg1 : arg2;
            if (strcasecmp(name, "Max") == 0 && has2) return arg1 > arg2 ? arg1 : arg2;
            return arg1;
        }
        if (strcasecmp(name, "PI") == 0) return 3.14159265358979323846;
        const RmMeasure *m = find_measure_const(c->skin, name);
        if (m) return m->num_val;
        const char *v = get_var(c->skin, name);
        if (v) return strtod(v, NULL);
    }
    return 0.0;
}

static double expr_mul(ExprCtx *c) {
    double v = expr_primary(c);
    for (;;) {
        expr_ws(c);
        if (*c->p == '*') { c->p++; v *= expr_primary(c); }
        else if (*c->p == '/') {
            c->p++;
            double d = expr_primary(c);
            v = (fabs(d) > 1e-12) ? (v / d) : 0.0;
        } else if (*c->p == '%') {
            c->p++;
            double d = expr_primary(c);
            v = (fabs(d) > 1e-12) ? fmod(v, d) : 0.0;
        } else break;
    }
    return v;
}

static double expr_add(ExprCtx *c) {
    double v = expr_mul(c);
    for (;;) {
        expr_ws(c);
        if (*c->p == '+') { c->p++; v += expr_mul(c); }
        else if (*c->p == '-') { c->p++; v -= expr_mul(c); }
        else break;
    }
    return v;
}

static double expr_cmp(ExprCtx *c) {
    double v = expr_add(c);
    for (;;) {
        expr_ws(c);
        if (c->p[0] == '>' && c->p[1] == '=') { c->p += 2; v = (v >= expr_add(c)) ? 1.0 : 0.0; }
        else if (c->p[0] == '<' && c->p[1] == '=') { c->p += 2; v = (v <= expr_add(c)) ? 1.0 : 0.0; }
        else if ((c->p[0] == '<' && c->p[1] == '>') || (c->p[0] == '!' && c->p[1] == '=')) { c->p += 2; v = (v != expr_add(c)) ? 1.0 : 0.0; }
        else if (c->p[0] == '=' && c->p[1] == '=') { c->p += 2; v = (v == expr_add(c)) ? 1.0 : 0.0; }
        else if (c->p[0] == '>') { c->p++; v = (v > expr_add(c)) ? 1.0 : 0.0; }
        else if (c->p[0] == '<') { c->p++; v = (v < expr_add(c)) ? 1.0 : 0.0; }
        else if (c->p[0] == '=') { c->p++; v = (v == expr_add(c)) ? 1.0 : 0.0; }
        else break;
    }
    return v;
}

static double expr_logic(ExprCtx *c) {
    double v = expr_cmp(c);
    for (;;) {
        expr_ws(c);
        if (c->p[0] == '&' && c->p[1] == '&') { c->p += 2; double r = expr_cmp(c); v = (v != 0.0 && r != 0.0) ? 1.0 : 0.0; }
        else if (c->p[0] == '|' && c->p[1] == '|') { c->p += 2; double r = expr_cmp(c); v = (v != 0.0 || r != 0.0) ? 1.0 : 0.0; }
        else break;
    }
    return v;
}

static double expr_ternary(ExprCtx *c) {
    double cond = expr_logic(c);
    expr_ws(c);
    if (*c->p == '?') {
        c->p++;
        double t = expr_ternary(c);
        expr_ws(c);
        double f = 0.0;
        if (*c->p == ':') { c->p++; f = expr_ternary(c); }
        return (cond != 0.0) ? t : f;
    }
    return cond;
}

void rm_expand_measures(const RmSkin *skin, const char *in, char *out, size_t out_sz) {
    if (!in || !out || out_sz == 0) return;
    size_t o = 0;
    for (size_t i = 0; in[i] && o + 1 < out_sz; ) {
        if (in[i] == '[') {
            const char *end = strchr(in + i + 1, ']');
            if (end && end > in + i + 1 && (size_t)(end - (in + i + 1)) < 64) {
                char mname[64];
                size_t mn = (size_t)(end - (in + i + 1));
                memcpy(mname, in + i + 1, mn);
                mname[mn] = '\0';
                char *colon = strchr(mname, ':');
                int prop_handled = 0;
                char rep[RM_MAX_STR];
                rep[0] = '\0';
                if (colon) {
                    *colon = '\0';
                    const char *prop = colon + 1;
                    if (strcmp(prop, "%") == 0) {
                        const RmMeasure *m = find_measure_const(skin, mname);
                        if (m) {
                            double range = m->max_val - m->min_val;
                            double pct = (range > 1e-9) ? ((m->num_val - m->min_val) / range) * 100.0 : 0.0;
                            if (pct < 0.0) pct = 0.0;
                            if (pct > 100.0) pct = 100.0;
                            snprintf(rep, sizeof(rep), "%.4f", pct);
                            prop_handled = 1;
                        }
                    } else if (strcasecmp(prop, "X") == 0 || strcasecmp(prop, "Y") == 0 ||
                               strcasecmp(prop, "W") == 0 || strcasecmp(prop, "H") == 0 ||
                               strcasecmp(prop, "XW") == 0 || strcasecmp(prop, "YH") == 0) {
                        for (int mi = 0; mi < skin->num_meters; mi++) {
                            if (strcasecmp(skin->meters[mi].name, mname) == 0) {
                                const RmMeter *mm = &skin->meters[mi];
                                double pv = 0.0;
                                if (strcasecmp(prop, "X") == 0) pv = mm->last_x;
                                else if (strcasecmp(prop, "Y") == 0) pv = mm->last_y;
                                else if (strcasecmp(prop, "W") == 0) pv = mm->last_w > 0 ? mm->last_w : mm->w;
                                else if (strcasecmp(prop, "H") == 0) pv = mm->last_h > 0 ? mm->last_h : mm->h;
                                else if (strcasecmp(prop, "XW") == 0) pv = mm->last_x + (mm->last_w > 0 ? mm->last_w : mm->w);
                                else if (strcasecmp(prop, "YH") == 0) pv = mm->last_y + (mm->last_h > 0 ? mm->last_h : mm->h);
                                snprintf(rep, sizeof(rep), "%.2f", pv);
                                prop_handled = 1;
                                break;
                            }
                        }
                    }
                }
                const RmMeasure *m = prop_handled ? NULL : find_measure_const(skin, mname);
                if (prop_handled || m) {
                    if (!prop_handled) {
                        int prev_op = (i > 0 && (in[i - 1] == '(' || in[i - 1] == '*' || in[i - 1] == '/' || in[i - 1] == '+' || in[i - 1] == '-'));
                        int next_op = (end[1] == '*' || end[1] == '/' || end[1] == '+' || end[1] == '-' || end[1] == ')');
                        if (prev_op || next_op) {
                            snprintf(rep, sizeof(rep), "%.6f", m->num_val);
                        } else {
                            copy_str(rep, sizeof(rep), m->text_val[0] ? m->text_val : "0");
                        }
                    }
                    size_t rn = strlen(rep);
                    if (o + rn >= out_sz) rn = out_sz - 1 - o;
                    memcpy(out + o, rep, rn);
                    o += rn;
                    i = (size_t)(end - in) + 1;
                    continue;
                }
            }
        }
        out[o++] = in[i++];
    }
    out[o] = '\0';
}

double rm_eval_expr(const char *expr, const RmSkin *skin) {
    if (!expr || !*expr) return 0.0;
    char step1[RM_MAX_LONG];
    if (skin) expand_vars(skin, expr, step1, sizeof(step1));
    else copy_str(step1, sizeof(step1), expr);
    char expanded[RM_MAX_LONG];
    if (skin) rm_expand_measures(skin, step1, expanded, sizeof(expanded));
    else copy_str(expanded, sizeof(expanded), step1);
    ExprCtx ctx = { .p = expanded, .skin = skin };
    return expr_ternary(&ctx);
}

static void resolve_rel_path(const char *base_dir, const char *rel, char *out, size_t out_sz) {
    if (!rel || !*rel) { out[0] = '\0'; return; }
    char norm[RM_MAX_LONG];
    size_t n = 0;
    for (size_t i = 0; rel[i] && n + 1 < sizeof(norm); i++) {
        norm[n++] = (rel[i] == '\\') ? '/' : rel[i];
    }
    norm[n] = '\0';
    if (norm[0] == '/' || (isalpha((unsigned char)norm[0]) && norm[1] == ':')) {
        copy_str(out, out_sz, norm);
    } else {
        snprintf(out, out_sz, "%s/%s", base_dir, norm);
    }
}

void rm_resolve_path(const char *base_dir, const char *rel, char *out, size_t out_sz) {
    resolve_rel_path(base_dir, rel, out, out_sz);
}

static void parse_substitutes(RmMeasure *ms, const char *spec) {
    ms->num_subs = 0;
    const char *p = spec;
    while (*p && ms->num_subs < RM_MAX_SUBS) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (*p != '"') break;
        p++;
        char *dst_f = ms->subs[ms->num_subs].from;
        size_t fi = 0;
        while (*p && *p != '"' && fi + 1 < sizeof(ms->subs[0].from)) dst_f[fi++] = *p++;
        dst_f[fi] = '\0';
        if (*p == '"') p++;
        while (*p == ' ' || *p == '\t') p++;
        if (*p != ':') break;
        p++;
        while (*p == ' ' || *p == '\t') p++;
        if (*p != '"') break;
        p++;
        char *dst_t = ms->subs[ms->num_subs].to;
        size_t ti = 0;
        while (*p && *p != '"' && ti + 1 < sizeof(ms->subs[0].to)) dst_t[ti++] = *p++;
        dst_t[ti] = '\0';
        if (*p == '"') p++;
        ms->num_subs++;
    }
}

static void apply_substitutes(const RmMeasure *ms, char *text, size_t sz) {
    if (ms->num_subs <= 0 || !text) return;
    char cur[RM_MAX_STR];
    copy_str(cur, sizeof(cur), text);
    for (int i = 0; i < ms->num_subs; i++) {
        const char *f = ms->subs[i].from;
        const char *t = ms->subs[i].to;
        if (!f[0]) continue;
        if (ms->regexp_sub) {
#ifndef _WIN32
            // Convert Rainmeter \1..\9 backreferences to GLib GRegex syntax seamlessly
            GError *err = NULL;
            GRegex *re = g_regex_new(f, (GRegexCompileFlags)0, (GRegexMatchFlags)0, &err);
            if (re) {
                gchar *rep = g_regex_replace(re, cur, -1, 0, t, (GRegexMatchFlags)0, &err);
                if (rep) {
                    copy_str(cur, sizeof(cur), rep);
                    g_free(rep);
                }
                g_regex_unref(re);
            }
            if (err) g_error_free(err);
#endif
        } else {
            // Non-regex Rainmeter Substitute replaces all occurrences of `from` with `to`
            if (strcmp(cur, f) == 0) {
                copy_str(cur, sizeof(cur), t);
            } else if (strstr(cur, f)) {
                char out[RM_MAX_STR];
                size_t fl = strlen(f), tl = strlen(t), o = 0;
                const char *p = cur;
                while (*p && o + 1 < sizeof(out)) {
                    if (strncmp(p, f, fl) == 0) {
                        size_t n = (tl < sizeof(out) - 1 - o) ? tl : (sizeof(out) - 1 - o);
                        memcpy(out + o, t, n);
                        o += n;
                        p += fl;
                    } else {
                        out[o++] = *p++;
                    }
                }
                out[o] = '\0';
                copy_str(cur, sizeof(cur), out);
            }
        }
    }
    copy_str(text, sz, cur);
    rm_decode_escapes(text, sz);
}

static void apply_kv(RmSkin *skin, const char *sec, const char *key, const char *raw_val,
                     int screen_w, int screen_h, int depth);

static void parse_ini_file(RmSkin *skin, const char *path, int screen_w, int screen_h, int depth) {
    if (depth > 4) return;
    size_t len = 0;
    char *text = read_file_utf8(path, &len);
    if (!text) return;

    char sec[96] = "";
    char *save = NULL;
    for (char *line = strtok_r(text, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        char *t = trim_ws(line);
        if (!*t || *t == ';' || *t == '#') continue;
        if (*t == '[') {
            char *end = strchr(t + 1, ']');
            if (end) {
                *end = '\0';
                copy_str(sec, sizeof(sec), trim_ws(t + 1));
            }
            continue;
        }
        char *eq = strchr(t, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim_ws(t);
        char *v = trim_ws(eq + 1);
        apply_kv(skin, sec, k, v, screen_w, screen_h, depth);
    }
    free(text);
}

static void init_default_meter(RmMeter *m) {
    memset(m, 0, sizeof(*m));
    copy_str(m->font_face, sizeof(m->font_face), "Inter");
    m->font_size = 13.0;
    m->font_color = (RmColor){ 0.92, 0.92, 0.94, 1.0 };
    m->bar_color = (RmColor){ 0.90, 0.90, 0.93, 1.0 };
    m->primary_color = (RmColor){ 0.85, 0.85, 0.90, 0.9 };
    m->line_color = (RmColor){ 0.90, 0.90, 0.93, 1.0 };
    m->solid_color = (RmColor){ 0.08, 0.08, 0.10, 0.55 };
    m->start_angle = -M_PI / 2.0;
    m->rotation_angle = 2.0 * M_PI;
    m->line_length = 28.0;
    m->line_start = 22.0;
    m->line_width = 4.0;
    m->image_alpha = 1.0;
    m->num_decimals = 0;
    m->update_divider = 1;
    m->rot_angle = 2.0 * M_PI;
    m->line_colors[0] = (RmColor){ 0.48, 0.72, 1.0, 0.95 };
    m->line_colors[1] = (RmColor){ 0.62, 0.86, 0.68, 0.95 };
    m->line_colors[2] = (RmColor){ 0.96, 0.77, 0.47, 0.95 };
    m->line_colors[3] = (RmColor){ 0.95, 0.55, 0.60, 0.95 };
}

static void apply_meter_kv(RmSkin *skin, RmMeter *mt, const char *key, const char *raw_val,
                           int screen_w, int screen_h, int depth);

static void apply_style_chain(RmSkin *skin, RmMeter *mt, const char *spec,
                              int screen_w, int screen_h, int depth) {
    if (depth > 4 || !spec || !spec[0]) return;
    char buf[RM_MAX_STR];
    copy_str(buf, sizeof(buf), spec);
    char *save = NULL;
    for (char *tok = strtok_r(buf, "|", &save); tok; tok = strtok_r(NULL, "|", &save)) {
        char *sname = trim_ws(tok);
        if (!*sname) continue;
        RmStyle *st = find_style(skin, sname);
        if (!st) continue;
        for (int i = 0; i < st->num_kvs; i++) {
            if (strcasecmp(st->kvs[i].key, "MeterStyle") == 0) {
                apply_style_chain(skin, mt, st->kvs[i].val, screen_w, screen_h, depth + 1);
            } else {
                apply_meter_kv(skin, mt, st->kvs[i].key, st->kvs[i].val, screen_w, screen_h, depth + 1);
            }
        }
    }
}

static int classify_mouse_action(const char *val) {
    if (!val || !val[0]) return 0;
    if (strcasestr(val, "SetPosition")) return 7;
    if (strcasestr(val, "Previous")) return 1;
    if (strcasestr(val, "Next")) return 2;
    if (strcasestr(val, "PlayPause")) return 3;
    if (strcasestr(val, "Pause")) return 5;
    if (strcasestr(val, "Play")) return 4;
    if (strcasestr(val, "Stop")) return 6;
    if (strcasestr(val, "!ShowMeter") || strcasestr(val, "!HideMeter") ||
        strcasestr(val, "!ToggleMeter") || strcasestr(val, "!SetOption") ||
        strcasestr(val, "!SetVariable") || strcasestr(val, "!UpdateMeter") ||
        strcasestr(val, "!Redraw") || strcasestr(val, "!Refresh")) return 8;
    if (strcasestr(val, "https://") || strcasestr(val, "http://")) return 9;
    return 0;
}

static void apply_kv(RmSkin *skin, const char *sec, const char *key, const char *raw_val,
                     int screen_w, int screen_h, int depth) {
    char val[1024];
    expand_vars(skin, raw_val, val, sizeof(val));
    rm_decode_escapes(val, sizeof(val));

    // Record raw section KVs for MeterStyle= inheritance (skipping reserved headers & @include)
    if (strncasecmp(key, "@include", 8) != 0 && strcasecmp(key, "Measure") != 0 &&
        strcasecmp(key, "Meter") != 0) {
        record_style_kv(skin, sec, key, raw_val);
    }

    // Handle @include in any section (including [Variables], as used by Mond & most .rmskin packs).
    if (strncasecmp(key, "@include", 8) == 0) {
        if (strstr(val, "..") != NULL) return;
        char inc_path[RM_MAX_LONG];
        resolve_rel_path(skin->skin_dir, val, inc_path, sizeof(inc_path));
        parse_ini_file(skin, inc_path, screen_w, screen_h, depth + 1);
        return;
    }

    if (strcasecmp(sec, "Variables") == 0) {
        set_var(skin, key, val);
        return;
    }

    if (strcasecmp(sec, "Rainmeter") == 0) {
        if (strcasecmp(key, "Update") == 0) {
            int ms = atoi(val);
            if (ms < 100) ms = 100;
            if (ms > 60000) ms = 60000;
            skin->update_ms = ms;
        } else if (strcasecmp(key, "BackgroundMode") == 0) {
            skin->bg_mode = atoi(val);
        } else if (strcasecmp(key, "SolidColor") == 0) {
            if (rm_parse_color(val, &skin->solid_color) == 0) skin->has_solid = 1;
        } else if (strcasecmp(key, "Author") == 0 && !skin->meta_author[0]) {
            copy_str(skin->meta_author, sizeof(skin->meta_author), val);
        } else if (strcasecmp(key, "Group") == 0) {
            copy_str(skin->group, sizeof(skin->group), val);
        } else if (strcasecmp(key, "OnRefreshAction") == 0) {
            copy_str(skin->on_refresh_action, sizeof(skin->on_refresh_action), raw_val);
        } else if (strcasecmp(key, "MouseScrollUpAction") == 0) {
            copy_str(skin->scroll_up_action, sizeof(skin->scroll_up_action), raw_val);
        } else if (strcasecmp(key, "MouseScrollDownAction") == 0) {
            copy_str(skin->scroll_down_action, sizeof(skin->scroll_down_action), raw_val);
        } else if (strncasecmp(key, "ContextTitle", 12) == 0) {
            int ci = (key[12] == '\0') ? 0 : (atoi(key + 12) - 1);
            if (ci >= 0 && ci < 8) {
                copy_str(skin->context_titles[ci], sizeof(skin->context_titles[0]), val);
                if (ci + 1 > skin->num_context) skin->num_context = ci + 1;
            }
        } else if (strncasecmp(key, "ContextAction", 13) == 0) {
            int ci = (key[13] == '\0') ? 0 : (atoi(key + 13) - 1);
            if (ci >= 0 && ci < 8) {
                copy_str(skin->context_actions[ci], sizeof(skin->context_actions[0]), raw_val);
                if (ci + 1 > skin->num_context) skin->num_context = ci + 1;
            }
        }
        return;
    }

    if (strcasecmp(sec, "Metadata") == 0) {
        if (strcasecmp(key, "Name") == 0) copy_str(skin->meta_name, sizeof(skin->meta_name), val);
        else if (strcasecmp(key, "Author") == 0) copy_str(skin->meta_author, sizeof(skin->meta_author), val);
        else if (strcasecmp(key, "Version") == 0) copy_str(skin->meta_version, sizeof(skin->meta_version), val);
        else if (strcasecmp(key, "Information") == 0) copy_str(skin->meta_info, sizeof(skin->meta_info), val);
        return;
    }

    // Measure section (identified by Measure= key OR existing measure name)
    RmMeasure *ms = find_measure(skin, sec);
    if (strcasecmp(key, "Measure") == 0) {
        if (!ms) {
            if (skin->num_measures >= RM_MAX_MEASURES) return;
            ms = &skin->measures[skin->num_measures++];
            memset(ms, 0, sizeof(*ms));
            copy_str(ms->name, sizeof(ms->name), sec);
            ms->max_val = 100.0;
            ms->if_last_state = -1;
        }
        if (strcasecmp(val, "Time") == 0) ms->kind = RM_M_TIME;
        else if (strcasecmp(val, "CPU") == 0) ms->kind = RM_M_CPU;
        else if (strcasecmp(val, "PhysicalMemory") == 0) ms->kind = RM_M_RAM;
        else if (strcasecmp(val, "SwapMemory") == 0) ms->kind = RM_M_SWAP;
        else if (strcasecmp(val, "FreeDiskSpace") == 0) ms->kind = RM_M_DISK;
        else if (strcasecmp(val, "Uptime") == 0) ms->kind = RM_M_UPTIME;
        else if (strcasecmp(val, "NetIn") == 0) ms->kind = RM_M_NET_IN;
        else if (strcasecmp(val, "NetOut") == 0) ms->kind = RM_M_NET_OUT;
        else if (strcasecmp(val, "Battery") == 0 || strcasecmp(val, "Power") == 0) ms->kind = RM_M_BATTERY;
        else if (strcasecmp(val, "Calc") == 0) ms->kind = RM_M_CALC;
        else if (strcasecmp(val, "String") == 0) ms->kind = RM_M_STRING;
        else if (strcasecmp(val, "Loop") == 0) { ms->kind = RM_M_LOOP; ms->loop_start = 1; ms->loop_end = 100; ms->loop_step = 1; ms->loop_cur = 0; }
        else if (strcasecmp(val, "RecycleManager") == 0) ms->kind = RM_M_RECYCLE;
        else if (strcasecmp(val, "SysInfo") == 0) ms->kind = RM_M_SYSINFO;
        else if (strcasecmp(val, "NowPlaying") == 0) ms->kind = RM_M_MEDIA;
        else if (strcasecmp(val, "Script") == 0) ms->kind = RM_M_SCRIPT;
        else if (strcasecmp(val, "Plugin") == 0) ms->kind = RM_M_UNSUPPORTED;
        else {
            ms->kind = RM_M_UNSUPPORTED;
            char note[96];
            snprintf(note, sizeof(note), "Measure=%s", val);
            add_unsupported(skin, note);
        }
        return;
    }

    if (ms) {
        if (strcasecmp(key, "Format") == 0) {
            size_t vl = strlen(val);
            if (vl >= 2 && val[0] == '"' && val[vl - 1] == '"') {
                char unq[RM_MAX_LONG];
                size_t cl = (vl - 2 < sizeof(unq) - 1) ? (vl - 2) : (sizeof(unq) - 1);
                memcpy(unq, val + 1, cl); unq[cl] = '\0';
                copy_str(ms->format, sizeof(ms->format), unq);
            } else {
                copy_str(ms->format, sizeof(ms->format), val);
            }
        }
        else if (strcasecmp(key, "Formula") == 0) copy_str(ms->formula, sizeof(ms->formula), val);
        else if (strcasecmp(key, "String") == 0) copy_str(ms->str_val, sizeof(ms->str_val), val);
        else if (strcasecmp(key, "Drive") == 0) copy_str(ms->drive, sizeof(ms->drive), val);
        else if (strcasecmp(key, "Processor") == 0) ms->cpu_index = atoi(val);
        else if (strcasecmp(key, "InvertMeasure") == 0) ms->invert = atoi(val) != 0;
        else if (strcasecmp(key, "Total") == 0) ms->total = atoi(val) != 0;
        else if (strcasecmp(key, "MinValue") == 0) ms->min_val = strtod(val, NULL);
        else if (strcasecmp(key, "MaxValue") == 0) { ms->max_val = strtod(val, NULL); ms->max_value_set = 1; }
        else if (strcasecmp(key, "UpdateDivider") == 0) ms->update_divider = atoi(val) > 0 ? atoi(val) : 1;
        else if (strcasecmp(key, "DrvType") == 0 || strcasecmp(key, "RecycleType") == 0)
            copy_str(ms->recycle_type, sizeof(ms->recycle_type), val);
        else if (strcasecmp(key, "SysInfoType") == 0)
            copy_str(ms->sysinfo_type, sizeof(ms->sysinfo_type), val);
        else if (strcasecmp(key, "StartValue") == 0) { ms->loop_start = strtod(val, NULL); ms->loop_cur = ms->loop_start - ms->loop_step; }
        else if (strcasecmp(key, "EndValue") == 0) ms->loop_end = strtod(val, NULL);
        else if (strcasecmp(key, "Increment") == 0) ms->loop_step = strtod(val, NULL);
        else if (strcasecmp(key, "LoopCount") == 0) ms->loop_count = atoi(val);
        else if (strcasecmp(key, "URL") == 0) {
            if (strncmp(val, "[", 1) == 0) copy_str(ms->wp_parent, sizeof(ms->wp_parent), val);
            else copy_str(ms->wp_url, sizeof(ms->wp_url), val);
        } else if (strcasecmp(key, "RegExp") == 0) copy_str(ms->wp_regexp, sizeof(ms->wp_regexp), val);
        else if (strcasecmp(key, "StringIndex") == 0) ms->wp_string_index = atoi(val);
        else if (strcasecmp(key, "UpdateRate") == 0) ms->wp_update_rate = atoi(val) > 0 ? atoi(val) : 900;
        else if (strcasecmp(key, "Type") == 0) copy_str(ms->audio_type, sizeof(ms->audio_type), val);
        else if (strcasecmp(key, "BandIdx") == 0) ms->audio_band = atoi(val);
        else if (strcasecmp(key, "ScriptFile") == 0) {
            if (val[0] && strstr(val, "..") == NULL)
                resolve_rel_path(skin->skin_dir, val, ms->script_path, sizeof(ms->script_path));
        } else if (strcasecmp(key, "Folder") == 0) {
            if (val[0] && strstr(val, "..") == NULL)
                resolve_rel_path(skin->skin_dir, val, ms->folder_path, sizeof(ms->folder_path));
        } else if (strcasecmp(key, "InfoType") == 0) {
            copy_str(ms->folder_type, sizeof(ms->folder_type), val);
        } else if (strcasecmp(key, "DestAddress") == 0 || strcasecmp(key, "Host") == 0) {
            copy_str(ms->ping_host, sizeof(ms->ping_host), val);
        } else if (strcasecmp(key, "Port") == 0) {
            ms->ping_port = atoi(val);
        } else if (strcasecmp(key, "PathName") == 0 || strcasecmp(key, "QuoteFile") == 0) {
            if (val[0] && strstr(val, "..") == NULL)
                resolve_rel_path(skin->skin_dir, val, ms->quote_path, sizeof(ms->quote_path));
        } else if (strcasecmp(key, "HWiNFOSensorInstance") == 0 || strcasecmp(key, "Index") == 0) {
            ms->sensor_index = atoi(val);
        } else if (strcasecmp(key, "ActionList1") == 0) {
            copy_str(ms->timer_action, sizeof(ms->timer_action), val);
        } else if (strcasecmp(key, "IfCondition") == 0) copy_str(ms->if_cond, sizeof(ms->if_cond), raw_val);
        else if (strcasecmp(key, "IfTrueAction") == 0) copy_str(ms->if_true_action, sizeof(ms->if_true_action), raw_val);
        else if (strcasecmp(key, "IfFalseAction") == 0) copy_str(ms->if_false_action, sizeof(ms->if_false_action), raw_val);
        else if (strcasecmp(key, "IfEqualValue") == 0) { ms->has_if_eq = 1; ms->if_eq_val = rm_eval_expr(val, skin); }
        else if (strcasecmp(key, "IfEqualAction") == 0) copy_str(ms->if_eq_action, sizeof(ms->if_eq_action), raw_val);
        else if (strcasecmp(key, "IfAboveValue") == 0) { ms->has_if_ab = 1; ms->if_ab_val = rm_eval_expr(val, skin); }
        else if (strcasecmp(key, "IfAboveAction") == 0) copy_str(ms->if_ab_action, sizeof(ms->if_ab_action), raw_val);
        else if (strcasecmp(key, "IfBelowValue") == 0) { ms->has_if_bl = 1; ms->if_bl_val = rm_eval_expr(val, skin); }
        else if (strcasecmp(key, "IfBelowAction") == 0) copy_str(ms->if_bl_action, sizeof(ms->if_bl_action), raw_val);
        else if (strcasecmp(key, "DefaultValue") == 0) copy_str(ms->input_default, sizeof(ms->input_default), val);
        else if (strcasecmp(key, "Command1") == 0) copy_str(ms->input_command, sizeof(ms->input_command), raw_val);
        else if (strcasecmp(key, "Plugin") == 0) {
            char pnorm[RM_MAX_STR];
            copy_str(pnorm, sizeof(pnorm), val);
            size_t pl = strlen(pnorm);
            if (pl > 4 && strcasecmp(pnorm + pl - 4, ".dll") == 0) pnorm[pl - 4] = '\0';
            copy_str(ms->raw_plugin, sizeof(ms->raw_plugin), pnorm);
            const char *pv = pnorm;
            if (strcasecmp(pv, "WebNowPlaying") == 0 || strcasecmp(pv, "NowPlaying") == 0 ||
                strcasecmp(pv, "SpotifyPlugin") == 0 || strcasecmp(pv, "GPMDPPlugin") == 0) {
                ms->kind = RM_M_MEDIA;
            } else if (strcasecmp(pv, "AudioLevel") == 0) {
                ms->kind = RM_M_AUDIO;
                ms->min_val = 0.0;
                ms->max_val = 1.0;
            } else if (strcasecmp(pv, "WebParser") == 0) {
                ms->kind = RM_M_WEBPARSER;
                if (ms->wp_update_rate <= 0) ms->wp_update_rate = 900;
            } else if (strcasecmp(pv, "RecycleManager") == 0) {
                ms->kind = RM_M_RECYCLE;
            } else if (strcasecmp(pv, "SysInfo") == 0) {
                ms->kind = RM_M_SYSINFO;
            } else if (strcasecmp(pv, "CoreTemp") == 0 || strcasecmp(pv, "HWiNFO") == 0 ||
                       strcasecmp(pv, "SpeedFan") == 0 || strcasecmp(pv, "MSIAfterburner") == 0) {
                ms->kind = RM_M_HWMON;
                copy_str(ms->sensor_type, sizeof(ms->sensor_type),
                         strcasestr(pv, "Afterburner") ? "gpu_load" : "cpu_temp");
            } else if (strcasecmp(pv, "FolderInfo") == 0 || strcasecmp(pv, "FileView") == 0) {
                ms->kind = RM_M_FOLDERINFO;
            } else if (strcasecmp(pv, "Ping") == 0 || strcasecmp(pv, "PingPlugin") == 0) {
                ms->kind = RM_M_PING;
            } else if (strcasecmp(pv, "Quote") == 0 || strcasecmp(pv, "QuotePlugin") == 0) {
                ms->kind = RM_M_QUOTE;
            } else if (strcasecmp(pv, "Chameleon") == 0 || strcasecmp(pv, "WallpaperColor") == 0) {
                ms->kind = RM_M_CHAMELEON;
            } else if (strcasecmp(pv, "ActionTimer") == 0) {
                ms->kind = RM_M_ACTIONTIMER;
            } else if (strcasecmp(pv, "InputText") == 0) {
                ms->is_input_text = 1;
                ms->kind = RM_M_STRING;
            } else if (strcasecmp(pv, "Mouse") == 0) {
                ms->kind = RM_M_CALC;
            } else {
                ms->kind = RM_M_UNSUPPORTED;
                char note[96];
                snprintf(note, sizeof(note), "Plugin=%s", val);
                add_unsupported(skin, note);
            }
        } else if (strcasecmp(key, "PlayerType") == 0 || strcasecmp(key, "Type") == 0) {
            if (ms->kind == RM_M_MEDIA) copy_str(ms->media_type, sizeof(ms->media_type), val);
            else copy_str(ms->audio_type, sizeof(ms->audio_type), val);
        } else if (strcasecmp(key, "Substitute") == 0) {
            parse_substitutes(ms, val);
        } else if (strcasecmp(key, "RegExpSubstitute") == 0) {
            ms->regexp_sub = atoi(val) != 0;
        }
        return;
    }

    // Meter section (identified by Meter= key OR existing meter name)
    RmMeter *mt = find_meter(skin, sec);
    if (strcasecmp(key, "Meter") == 0) {
        if (!mt) {
            if (skin->num_meters >= RM_MAX_METERS) return;
            mt = &skin->meters[skin->num_meters++];
            init_default_meter(mt);
            copy_str(mt->name, sizeof(mt->name), sec);
        }
        if (strcasecmp(val, "String") == 0) mt->kind = RM_T_STRING;
        else if (strcasecmp(val, "Bar") == 0) { mt->kind = RM_T_BAR; mt->bar_vertical = 1; }
        else if (strcasecmp(val, "Roundline") == 0) mt->kind = RM_T_ROUNDLINE;
        else if (strcasecmp(val, "Histogram") == 0) mt->kind = RM_T_HISTOGRAM;
        else if (strcasecmp(val, "Shape") == 0) mt->kind = RM_T_SHAPE;
        else if (strcasecmp(val, "Image") == 0) mt->kind = RM_T_IMAGE;
        else if (strcasecmp(val, "Line") == 0) mt->kind = RM_T_LINE;
        else if (strcasecmp(val, "Rotator") == 0) mt->kind = RM_T_ROTATOR;
        else if (strcasecmp(val, "Button") == 0) mt->kind = RM_T_BUTTON;
        return;
    }

    if (!mt) return;
    if (strcasecmp(key, "MeterStyle") == 0) {
        apply_style_chain(skin, mt, val, screen_w, screen_h, depth + 1);
        return;
    }
    apply_meter_kv(skin, mt, key, raw_val, screen_w, screen_h, depth);
}

static void apply_meter_kv(RmSkin *skin, RmMeter *mt, const char *key, const char *raw_val,
                           int screen_w, int screen_h, int depth) {
    (void)screen_w; (void)screen_h; (void)depth;
    char val[RM_MAX_LONG];
    expand_vars(skin, raw_val, val, sizeof(val));
    rm_decode_escapes(val, sizeof(val));

    if (strcasecmp(key, "Group") == 0) copy_str(mt->group, sizeof(mt->group), val);
    else if (strcasecmp(key, "UpdateDivider") == 0) mt->update_divider = atoi(val) > 0 ? atoi(val) : 1;
    else if (strcasecmp(key, "X") == 0) { mt->has_x = 1; copy_str(mt->x_expr, sizeof(mt->x_expr), val); }
    else if (strcasecmp(key, "Y") == 0) { mt->has_y = 1; copy_str(mt->y_expr, sizeof(mt->y_expr), val); }
    else if (strcasecmp(key, "W") == 0) { mt->has_w = 1; mt->w = rm_eval_expr(val, skin); }
    else if (strcasecmp(key, "H") == 0) { mt->has_h = 1; mt->h = rm_eval_expr(val, skin); }
    else if (strcasecmp(key, "Angle") == 0) mt->angle = rm_eval_expr(val, skin);
    else if (strcasecmp(key, "Padding") == 0) {
        int l = 0, t = 0, r = 0, b = 0;
        int n = sscanf(val, " %d , %d , %d , %d", &l, &t, &r, &b);
        if (n >= 1) { mt->pad_l = l; mt->pad_t = n >= 2 ? t : l; mt->pad_r = n >= 3 ? r : l; mt->pad_b = n >= 4 ? b : mt->pad_t; }
    } else if (strcasecmp(key, "Hidden") == 0) mt->hidden = atoi(val) != 0;
    else if (strcasecmp(key, "DynamicVariables") == 0) mt->dynamic_vars = atoi(val) != 0;
    else if (strcasecmp(key, "MeasureName") == 0) {
        copy_str(mt->measure_names[0], sizeof(mt->measure_names[0]), val);
        if (mt->num_measures < 1) mt->num_measures = 1;
    } else if (strncasecmp(key, "MeasureName", 11) == 0 && isdigit((unsigned char)key[11])) {
        int idx = atoi(key + 11) - 1;
        if (idx >= 0 && idx < 4) {
            copy_str(mt->measure_names[idx], sizeof(mt->measure_names[0]), val);
            if (idx + 1 > mt->num_measures) mt->num_measures = idx + 1;
        }
    } else if (strcasecmp(key, "Text") == 0) {
        size_t vl = strlen(val);
        if (vl >= 2 && val[0] == '"' && val[vl - 1] == '"') {
            char unq[RM_MAX_LONG];
            size_t cl = (vl - 2 < sizeof(unq) - 1) ? (vl - 2) : (sizeof(unq) - 1);
            memcpy(unq, val + 1, cl); unq[cl] = '\0';
            copy_str(mt->text, sizeof(mt->text), unq);
        } else {
            copy_str(mt->text, sizeof(mt->text), val);
        }
    }
    else if (strcasecmp(key, "Prefix") == 0) copy_str(mt->prefix, sizeof(mt->prefix), val);
    else if (strcasecmp(key, "Postfix") == 0) copy_str(mt->postfix, sizeof(mt->postfix), val);
    else if (strcasecmp(key, "FontFace") == 0) copy_str(mt->font_face, sizeof(mt->font_face), val);
    else if (strcasecmp(key, "FontSize") == 0) {
        double fs = rm_eval_expr(val, skin);
        if (fs >= 4.0 && fs <= 240.0) mt->font_size = fs;
    } else if (strcasecmp(key, "FontColor") == 0) {
        copy_str(mt->font_color_expr, sizeof(mt->font_color_expr), raw_val);
        rm_parse_color(val, &mt->font_color);
    } else if (strcasecmp(key, "FontEffectColor") == 0) {
        if (rm_parse_color(val, &mt->font_effect_color) == 0) mt->has_font_effect = 1;
    } else if (strcasecmp(key, "StringEffect") == 0) {
        if (strcasecmp(val, "Border") == 0) mt->string_effect = 2;
        else if (strcasecmp(val, "Shadow") == 0) mt->string_effect = 1;
        else mt->string_effect = 0;
    } else if (strcasecmp(key, "StringStyle") == 0) {
        mt->bold = strcasestr(val, "Bold") != NULL;
        mt->italic = strcasestr(val, "Italic") != NULL;
    } else if (strncasecmp(key, "InlineSetting", 13) == 0) {
        const char *bar = strchr(val, '|');
        if (bar) {
            bar++;
            const char *bar2 = strchr(bar, '|');
            char arg[96];
            if (bar2) {
                size_t en = (size_t)(bar2 - bar);
                if (en >= sizeof(arg)) en = sizeof(arg) - 1;
                memcpy(arg, bar, en);
                arg[en] = '\0';
            } else {
                copy_str(arg, sizeof(arg), bar);
            }
            char *ta = trim_ws(arg);
            if (strncasecmp(val, "CharacterSpacing", 16) == 0) {
                mt->char_spacing = rm_eval_expr(ta, skin);
            } else if (strncasecmp(val, "Color", 5) == 0) {
                if (rm_parse_color(ta, &mt->inline_color) == 0) mt->has_inline_color = 1;
            } else if (strncasecmp(val, "Size", 4) == 0) {
                mt->inline_size = rm_eval_expr(ta, skin);
            } else if (strncasecmp(val, "Weight", 6) == 0) {
                mt->inline_weight = atoi(ta);
            } else if (strncasecmp(val, "Face", 4) == 0) {
                copy_str(mt->inline_face, sizeof(mt->inline_face), ta);
            } else if (strncasecmp(val, "Shadow", 6) == 0) {
                double dx = 1.5, dy = 1.5, blur = 0.0;
                int n = sscanf(ta, " %lf | %lf | %lf", &dx, &dy, &blur);
                (void)blur;
                if (n >= 1) {
                    mt->has_inline_shadow = 1;
                    mt->inline_shadow_dx = dx;
                    mt->inline_shadow_dy = (n >= 2) ? dy : dx;
                    mt->inline_shadow_color = (RmColor){ 0.0, 0.0, 0.0, 0.65 };
                    const char *last = strrchr(bar, '|');
                    if (last && last > bar) rm_parse_color(last + 1, &mt->inline_shadow_color);
                }
            }
        }
        if (strncasecmp(val, "Underline", 9) == 0) mt->underline = 1;
    } else if (strcasecmp(key, "StringCase") == 0) {
        if (strcasecmp(val, "Upper") == 0) mt->str_case = 1;
        else if (strcasecmp(val, "Lower") == 0) mt->str_case = 2;
        else if (strcasecmp(val, "Proper") == 0) mt->str_case = 3;
    } else if (strcasecmp(key, "StringAlign") == 0) {
        if (strcasestr(val, "Center") != NULL) {
            if (strcasecmp(val, "LeftCenter") == 0) { mt->align = RM_ALIGN_LEFT; mt->valign = RM_VALIGN_CENTER; }
            else if (strcasecmp(val, "RightCenter") == 0) { mt->align = RM_ALIGN_RIGHT; mt->valign = RM_VALIGN_CENTER; }
            else if (strcasecmp(val, "CenterCenter") == 0) { mt->align = RM_ALIGN_CENTER; mt->valign = RM_VALIGN_CENTER; }
            else mt->align = RM_ALIGN_CENTER;
        } else if (strcasestr(val, "Right") != NULL) {
            mt->align = RM_ALIGN_RIGHT;
        } else {
            mt->align = RM_ALIGN_LEFT;
        }
        if (strcasestr(val, "Bottom") != NULL) mt->valign = RM_VALIGN_BOTTOM;
    } else if (strcasecmp(key, "NumOfDecimals") == 0) mt->num_decimals = atoi(val);
    else if (strcasecmp(key, "AutoScale") == 0) mt->autoscale = atoi(val) != 0;
    else if (strcasecmp(key, "Percentual") == 0) mt->percentual = atoi(val) != 0;
    else if (strcasecmp(key, "ClipString") == 0) mt->clip_string = atoi(val);
    else if (strcasecmp(key, "SolidColor") == 0) {
        copy_str(mt->solid_color_expr, sizeof(mt->solid_color_expr), raw_val);
        if (rm_parse_color(val, &mt->solid_color) == 0) mt->has_solid = 1;
    } else if (strcasecmp(key, "CornerRadius") == 0) mt->corner_radius = atoi(val);
    else if (strcasecmp(key, "BarColor") == 0) {
        if (rm_parse_color(val, &mt->bar_color) == 0) mt->has_bar_color = 1;
    } else if (strcasecmp(key, "BarOrientation") == 0) {
        mt->bar_vertical = (strcasecmp(val, "Vertical") == 0);
    } else if (strcasecmp(key, "Flip") == 0) mt->bar_flip = atoi(val) != 0;
    else if (strcasecmp(key, "StartAngle") == 0) {
        mt->start_angle = rm_eval_expr(val, skin);
        mt->rot_start_angle = mt->start_angle;
    } else if (strcasecmp(key, "RotationAngle") == 0) {
        mt->rotation_angle = rm_eval_expr(val, skin);
        mt->rot_angle = mt->rotation_angle;
    } else if (strcasecmp(key, "LineLength") == 0) mt->line_length = rm_eval_expr(val, skin);
    else if (strcasecmp(key, "LineStart") == 0) mt->line_start = rm_eval_expr(val, skin);
    else if (strcasecmp(key, "LineWidth") == 0) mt->line_width = rm_eval_expr(val, skin);
    else if (strcasecmp(key, "LineColor") == 0) {
        rm_parse_color(val, &mt->line_color);
        rm_parse_color(val, &mt->line_colors[0]);
    } else if (strncasecmp(key, "LineColor", 9) == 0 && isdigit((unsigned char)key[9])) {
        int ci = atoi(key + 9) - 1;
        if (ci >= 0 && ci < 4) rm_parse_color(val, &mt->line_colors[ci]);
    } else if (strcasecmp(key, "Solid") == 0) mt->solid_round = atoi(val) != 0;
    else if (strcasecmp(key, "PrimaryColor") == 0) rm_parse_color(val, &mt->primary_color);
    else if (strcasecmp(key, "Shape") == 0 || (strncasecmp(key, "Shape", 5) == 0 && isdigit((unsigned char)key[5]))) {
        int si = (key[5] == '\0') ? 0 : (atoi(key + 5) - 1);
        if (si >= 0 && si < RM_MAX_SHAPES) {
            copy_str(mt->shape_specs[si], sizeof(mt->shape_specs[0]), val);
            if (si + 1 > mt->num_shapes) mt->num_shapes = si + 1;
        }
    } else if (mt->kind == RM_T_SHAPE && strchr(val, ';') && strchr(val, '|')) {
        /* Named Rainmeter Shape gradient definition, e.g.:
         * BGGradient=235 | 52,153,197,255 ; 0.0 | 81,74,157,255 ; 1.0 */
        int gi = -1;
        for (int k = 0; k < mt->num_grads; k++) {
            if (strcasecmp(mt->grad_names[k], key) == 0) { gi = k; break; }
        }
        if (gi < 0 && mt->num_grads < RM_MAX_GRADS) gi = mt->num_grads++;
        if (gi >= 0) {
            copy_str(mt->grad_names[gi], sizeof(mt->grad_names[0]), key);
            copy_str(mt->grad_specs[gi], sizeof(mt->grad_specs[0]), val);
        }
    } else if (strcasecmp(key, "ImageName") == 0) {
        copy_str(mt->image_expr, sizeof(mt->image_expr), val);
        if (val[0] != '[' && strstr(val, "..") == NULL)
            resolve_rel_path(skin->skin_dir, val, mt->image_path, sizeof(mt->image_path));
    } else if (strcasecmp(key, "Path") == 0) {
        if (val[0] && strstr(val, "..") == NULL)
            resolve_rel_path(skin->skin_dir, val, mt->image_dir, sizeof(mt->image_dir));
    } else if (strcasecmp(key, "MaskImageName") == 0) {
        if (val[0] && strstr(val, "..") == NULL)
            resolve_rel_path(skin->skin_dir, val, mt->mask_image_path, sizeof(mt->mask_image_path));
    } else if (strcasecmp(key, "ButtonImage") == 0) {
        if (val[0] && strstr(val, "..") == NULL)
            resolve_rel_path(skin->skin_dir, val, mt->button_image_path, sizeof(mt->button_image_path));
    } else if (strcasecmp(key, "Greyscale") == 0) mt->greyscale = atoi(val) != 0;
    else if (strcasecmp(key, "ImageFlip") == 0) {
        if (strcasecmp(val, "Horizontal") == 0) mt->image_flip = 1;
        else if (strcasecmp(val, "Vertical") == 0) mt->image_flip = 2;
        else if (strcasecmp(val, "Both") == 0) mt->image_flip = 3;
    } else if (strcasecmp(key, "ImageRotate") == 0) mt->image_rotate_deg = rm_eval_expr(val, skin);
    else if (strcasecmp(key, "OffsetX") == 0) mt->offset_x = rm_eval_expr(val, skin);
    else if (strcasecmp(key, "OffsetY") == 0) mt->offset_y = rm_eval_expr(val, skin);
    else if (strcasecmp(key, "ImageTint") == 0) {
        if (rm_parse_color(val, &mt->image_tint) == 0) mt->has_tint = 1;
    } else if (strcasecmp(key, "LeftMouseUpAction") == 0) {
        copy_str(mt->mouse_action, sizeof(mt->mouse_action), raw_val);
        mt->action_kind = classify_mouse_action(val);
    } else if (strcasecmp(key, "LeftMouseDownAction") == 0) {
        copy_str(mt->left_down_action, sizeof(mt->left_down_action), raw_val);
        if (mt->action_kind == 0) mt->action_kind = classify_mouse_action(val);
    } else if (strcasecmp(key, "LeftMouseDragAction") == 0) {
        copy_str(mt->left_drag_action, sizeof(mt->left_drag_action), raw_val);
        if (mt->action_kind == 0) mt->action_kind = 8;
    } else if (strcasecmp(key, "MouseOverAction") == 0) {
        copy_str(mt->mouse_over_action, sizeof(mt->mouse_over_action), raw_val);
    } else if (strcasecmp(key, "MouseLeaveAction") == 0) {
        copy_str(mt->mouse_leave_action, sizeof(mt->mouse_leave_action), raw_val);
    } else if (strcasecmp(key, "RightMouseUpAction") == 0) {
        copy_str(mt->right_mouse_action, sizeof(mt->right_mouse_action), raw_val);
    } else if (strcasecmp(key, "MouseScrollUpAction") == 0) {
        copy_str(mt->scroll_up_action, sizeof(mt->scroll_up_action), raw_val);
    } else if (strcasecmp(key, "MouseScrollDownAction") == 0) {
        copy_str(mt->scroll_down_action, sizeof(mt->scroll_down_action), raw_val);
    } else if (strcasecmp(key, "ImageAlpha") == 0) {
        double a = strtod(val, NULL);
        mt->image_alpha = (a > 1.0) ? (a / 255.0) : a;
        if (mt->image_alpha < 0.0) mt->image_alpha = 0.0;
        if (mt->image_alpha > 1.0) mt->image_alpha = 1.0;
    } else if (strcasecmp(key, "PreserveAspectRatio") == 0) mt->preserve_aspect = atoi(val) != 0;
}

int rm_load_skin(const char *ini_path, int screen_w, int screen_h, RmSkin *out) {
    if (!ini_path || !out) return -1;
    if (conky_is_conky_file(ini_path))
        return conky_load_skin(ini_path, screen_w, screen_h, out);
    struct stat st;
    if (rm_stat_utf8(ini_path, &st) != 0) return -1;

    memset(out, 0, sizeof(*out));
    /* Normalize separators to '/' internally so both Windows & Linux paths work identically */
    size_t pn = 0;
    for (size_t i = 0; ini_path[i] && pn + 1 < sizeof(out->skin_path); i++)
        out->skin_path[pn++] = (ini_path[i] == '\\') ? '/' : ini_path[i];
    out->skin_path[pn] = '\0';
    out->mtime = st.st_mtime;
    out->update_ms = 1000;

    // Derive skin directory
    const char *slash = strrchr(out->skin_path, '/');
    if (slash) {
        size_t dn = (size_t)(slash - out->skin_path);
        if (dn >= sizeof(out->skin_dir)) dn = sizeof(out->skin_dir) - 1;
        memcpy(out->skin_dir, out->skin_path, dn);
        out->skin_dir[dn] = '\0';
        copy_str(out->meta_name, sizeof(out->meta_name), slash + 1);
    } else {
        copy_str(out->skin_dir, sizeof(out->skin_dir), ".");
        copy_str(out->meta_name, sizeof(out->meta_name), out->skin_path);
    }

    // Built-in Rainmeter variables (including #@# -> nearest @Resources/ folder)
    char buf[RM_MAX_LONG];
    set_var(out, "CURRENTPATH", out->skin_dir);
    set_var(out, "CURRENTFILE", out->skin_path);
    set_var(out, "MPMode", "NowPlaying");
    {
        char probe[RM_MAX_LONG];
        copy_str(probe, sizeof(probe), out->skin_dir);
        for (int up = 0; up < 4; up++) {
            char cand[RM_MAX_LONG];
            struct stat rst;
            snprintf(cand, sizeof(cand), "%s/@Resources", probe);
            if (rm_stat_utf8(cand, &rst) == 0 && rm_is_dir_mode(rst.st_mode)) {
                snprintf(buf, sizeof(buf), "%s/", cand);
                set_var(out, "@", buf);
                snprintf(buf, sizeof(buf), "%s/", probe);
                set_var(out, "ROOTCONFIGPATH", buf);
                copy_str(out->root_config_path, sizeof(out->root_config_path), buf);
                const char *rsl = strrchr(probe, '/');
                copy_str(out->root_config, sizeof(out->root_config), rsl ? (rsl + 1) : probe);
                set_var(out, "ROOTCONFIG", out->root_config);
                size_t rlen = strlen(probe);
                if (strncmp(out->skin_dir, probe, rlen) == 0 && out->skin_dir[rlen] == '/') {
                    snprintf(out->current_config, sizeof(out->current_config), "%s/%s",
                             out->root_config, out->skin_dir + rlen + 1);
                } else {
                    copy_str(out->current_config, sizeof(out->current_config), out->root_config);
                }
                set_var(out, "CURRENTCONFIG", out->current_config);
                /* Derive SKINSPATH (parent of ROOTCONFIGPATH) */
                if (rsl && rsl > probe) {
                    char sp[RM_MAX_LONG];
                    size_t sln = (size_t)(rsl - probe);
                    if (sln >= sizeof(sp)) sln = sizeof(sp) - 1;
                    memcpy(sp, probe, sln); sp[sln] = '\0';
                    snprintf(buf, sizeof(buf), "%s/", sp);
                    set_var(out, "SKINSPATH", buf);
                }
                break;
            }
            char *sl = strrchr(probe, '/');
            if (!sl || sl == probe) break;
            *sl = '\0';
        }
        if (!out->root_config_path[0]) {
            snprintf(out->root_config_path, sizeof(out->root_config_path), "%s/", out->skin_dir);
            set_var(out, "ROOTCONFIGPATH", out->root_config_path);
            const char *rsl = strrchr(out->skin_dir, '/');
            copy_str(out->root_config, sizeof(out->root_config), rsl ? (rsl + 1) : out->skin_dir);
            set_var(out, "ROOTCONFIG", out->root_config);
            copy_str(out->current_config, sizeof(out->current_config), out->root_config);
            set_var(out, "CURRENTCONFIG", out->current_config);
        }
    }
    snprintf(buf, sizeof(buf), "%d", screen_w > 0 ? screen_w : 1920);
    set_var(out, "SCREENAREAWIDTH", buf);
    set_var(out, "WORKAREAWIDTH", buf);
    snprintf(buf, sizeof(buf), "%d", screen_h > 0 ? screen_h : 1080);
    set_var(out, "SCREENAREAHEIGHT", buf);
    set_var(out, "WORKAREAHEIGHT", buf);

    parse_ini_file(out, out->skin_path, screen_w, screen_h, 0);

    // Strip .ini suffix if Metadata Name wasn't supplied
    char *dot = strrchr(out->meta_name, '.');
    if (dot && strcasecmp(dot, ".ini") == 0) *dot = '\0';
    return 0;
}

const RmMeasure *rm_find_measure(const RmSkin *skin, const char *name) {
    return find_measure_const(skin, name);
}

RmMeasure *rm_find_measure_mut(RmSkin *skin, const char *name) {
    return skin && name ? find_measure(skin, name) : NULL;
}

RmMeter *rm_find_meter_mut(RmSkin *skin, const char *name) {
    return skin && name ? find_meter(skin, name) : NULL;
}

const RmStyle *rm_find_style_const(const RmSkin *skin, const char *name) {
    if (!skin || !name) return NULL;
    for (int i = 0; i < skin->num_styles; i++) {
        if (strcasecmp(skin->styles[i].name, name) == 0) return &skin->styles[i];
    }
    return NULL;
}

const char *rm_find_style_kv(const RmSkin *skin, const char *style_name, const char *key) {
    const RmStyle *st = rm_find_style_const(skin, style_name);
    if (!st || !key) return NULL;
    for (int i = 0; i < st->num_kvs; i++) {
        if (strcasecmp(st->kvs[i].key, key) == 0) return st->kvs[i].val;
    }
    return NULL;
}

const char *rm_get_var(const RmSkin *skin, const char *key) {
    return get_var(skin, key);
}

int rm_write_key_value_file(const char *path, const char *section, const char *key, const char *value) {
    if (!path || !path[0] || !section || !section[0] || !key || !key[0]) return -1;
    if (strstr(path, "..") != NULL) return -1;
    size_t len = 0;
    char *text = read_file_utf8(path, &len);
    size_t cap = (text ? len : 0) + strlen(section) + strlen(key) + strlen(value ? value : "") + 128;
    char *out = (char *)malloc(cap);
    if (!out) { free(text); return -1; }
    size_t o = 0;
    int in_sec = 0, found_sec = 0, wrote_key = 0;
    size_t klen = strlen(key);
    const char *vstr = value ? value : "";

    if (text) {
        char *p = text;
        while (*p) {
            char *eol = strchr(p, '\n');
            size_t line_len = eol ? (size_t)(eol - p + 1) : strlen(p);
            char line[2048];
            size_t cl = line_len < sizeof(line) - 1 ? line_len : sizeof(line) - 1;
            memcpy(line, p, cl);
            line[cl] = '\0';
            while (cl > 0 && (line[cl - 1] == '\n' || line[cl - 1] == '\r')) line[--cl] = '\0';
            char *t = trim_ws(line);

            if (t[0] == '[' && strchr(t, ']')) {
                char *rb = strchr(t, ']');
                char sname[128];
                size_t sn = (size_t)(rb - (t + 1));
                if (sn >= sizeof(sname)) sn = sizeof(sname) - 1;
                memcpy(sname, t + 1, sn); sname[sn] = '\0';
                char *st = trim_ws(sname);
                if (in_sec && !wrote_key) {
                    o += (size_t)snprintf(out + o, cap - o, "%s=%s\n", key, vstr);
                    wrote_key = 1;
                }
                in_sec = (strcasecmp(st, section) == 0);
                if (in_sec) found_sec = 1;
                memcpy(out + o, p, line_len); o += line_len;
            } else if (in_sec && !wrote_key && t[0] != ';' && t[0] != '#') {
                char *eq = strchr(t, '=');
                if (eq) {
                    size_t kn = (size_t)(eq - t);
                    while (kn > 0 && (t[kn - 1] == ' ' || t[kn - 1] == '\t')) kn--;
                    if (kn == klen && strncasecmp(t, key, klen) == 0) {
                        o += (size_t)snprintf(out + o, cap - o, "%s=%s\n", key, vstr);
                        wrote_key = 1;
                        p = eol ? (eol + 1) : (p + line_len);
                        continue;
                    }
                }
                memcpy(out + o, p, line_len); o += line_len;
            } else {
                memcpy(out + o, p, line_len); o += line_len;
            }
            p = eol ? (eol + 1) : (p + line_len);
        }
        free(text);
    }

    if (!found_sec) {
        if (o > 0 && out[o - 1] != '\n') out[o++] = '\n';
        o += (size_t)snprintf(out + o, cap - o, "\n[%s]\n%s=%s\n", section, key, vstr);
    } else if (in_sec && !wrote_key) {
        if (o > 0 && out[o - 1] != '\n') out[o++] = '\n';
        o += (size_t)snprintf(out + o, cap - o, "%s=%s\n", key, vstr);
    }

    char tmp[RM_MAX_LONG + 32];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *fp = rm_fopen_utf8(tmp, "wb");
    if (!fp) { free(out); return -1; }
    size_t wn = fwrite(out, 1, o, fp);
    fclose(fp);
    free(out);
    if (wn != o) { remove(tmp); return -1; }
#ifdef _WIN32
    remove(path);
#endif
    if (rename(tmp, path) != 0) { remove(tmp); return -1; }
    return 0;
}

void rm_set_meter_hidden(RmSkin *skin, const char *name, int hidden) {
    RmMeter *mt = rm_find_meter_mut(skin, name);
    if (!mt) return;
    if (hidden < 0) mt->hidden = !mt->hidden;
    else mt->hidden = hidden ? 1 : 0;
}

void rm_set_group_hidden(RmSkin *skin, const char *group, int hidden) {
    if (!skin || !group || !group[0]) return;
    for (int i = 0; i < skin->num_meters; i++) {
        if (skin->meters[i].group[0] && strcasestr(skin->meters[i].group, group)) {
            if (hidden < 0) skin->meters[i].hidden = !skin->meters[i].hidden;
            else skin->meters[i].hidden = hidden ? 1 : 0;
        }
    }
}

int rm_compat_pct(const RmSkin *skin) {
    if (!skin || skin->num_measures <= 0) return 100;
    int sup = 0;
    for (int i = 0; i < skin->num_measures; i++) {
        if (skin->measures[i].kind != RM_M_UNSUPPORTED && skin->measures[i].kind != RM_M_NONE)
            sup++;
    }
    return (sup * 100) / skin->num_measures;
}

void rm_apply_str_case(char *s, int mode) {
    if (mode == 1) {
        for (; *s; s++) *s = (char)toupper((unsigned char)*s);
    } else if (mode == 2) {
        for (; *s; s++) *s = (char)tolower((unsigned char)*s);
    } else if (mode == 3) {
        int cap = 1;
        for (; *s; s++) {
            if (isspace((unsigned char)*s) || *s == '-' || *s == '_') cap = 1;
            else if (cap) { *s = (char)toupper((unsigned char)*s); cap = 0; }
            else *s = (char)tolower((unsigned char)*s);
        }
    }
}

void rm_update_skin(RmSkin *skin, const RmMetrics *metrics, int screen_w, int screen_h) {
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    skin->tick_count++;

    for (int i = 0; i < skin->num_measures; i++) {
        RmMeasure *m = &skin->measures[i];
        if (m->update_divider > 1 && (skin->tick_count % m->update_divider) != 1)
            continue;
        switch (m->kind) {
            case RM_M_TIME: {
                const char *fmt = m->format[0] ? m->format : "%H:%M";
                strftime(m->text_val, sizeof(m->text_val), fmt, &tmv);
                apply_substitutes(m, m->text_val, sizeof(m->text_val));
                m->num_val = (double)(tmv.tm_hour * 3600 + tmv.tm_min * 60 + tmv.tm_sec);
                break;
            }
            case RM_M_CPU: {
                double pct = metrics->cpu_total;
                if (m->cpu_index > 0 && m->cpu_index <= metrics->num_cores)
                    pct = metrics->cpu_cores[m->cpu_index - 1];
                if (m->invert) pct = 100.0 - pct;
                m->num_val = pct;
                m->min_val = 0.0;
                if (!m->max_value_set) m->max_val = 100.0;
                snprintf(m->text_val, sizeof(m->text_val), "%.0f", pct);
                break;
            }
            case RM_M_RAM: {
                double total = metrics->ram_total_bytes > 0 ? metrics->ram_total_bytes : 1.0;
                double val = m->total ? total : (m->invert ? metrics->ram_used_bytes : (total - metrics->ram_used_bytes));
                m->num_val = val;
                m->min_val = 0.0;
                m->max_val = total;
                rm_format_bytes(val, 1, m->text_val, sizeof(m->text_val));
                break;
            }
            case RM_M_SWAP: {
                double total = metrics->swap_total_bytes > 0 ? metrics->swap_total_bytes : 1.0;
                double val = m->total ? total : (m->invert ? metrics->swap_used_bytes : (total - metrics->swap_used_bytes));
                m->num_val = val;
                m->min_val = 0.0;
                m->max_val = total;
                rm_format_bytes(val, 1, m->text_val, sizeof(m->text_val));
                break;
            }
            case RM_M_DISK: {
#ifdef _WIN32
                wchar_t wd[64] = L"C:\\";
                if (m->drive[0] && isalpha((unsigned char)m->drive[0])) {
                    wd[0] = (wchar_t)m->drive[0];
                    wd[1] = L':'; wd[2] = L'\\'; wd[3] = L'\0';
                }
                ULARGE_INTEGER avail_b = {0}, total_b = {0}, free_b = {0};
                if (GetDiskFreeSpaceExW(wd, &avail_b, &total_b, &free_b) && total_b.QuadPart > 0) {
                    double total = (double)total_b.QuadPart;
                    double avail = (double)avail_b.QuadPart;
                    double val = m->total ? total : (m->invert ? (total - avail) : avail);
                    m->num_val = val;
                    m->min_val = 0.0;
                    m->max_val = total;
                    rm_format_bytes(val, 1, m->text_val, sizeof(m->text_val));
                }
#else
                const char *mp = (m->drive[0] == '/') ? m->drive : "/";
                struct statvfs sv;
                if (statvfs(mp, &sv) == 0 && sv.f_blocks > 0) {
                    double total = (double)sv.f_blocks * (double)sv.f_frsize;
                    double avail = (double)sv.f_bavail * (double)sv.f_frsize;
                    double val = m->total ? total : (m->invert ? (total - avail) : avail);
                    m->num_val = val;
                    m->min_val = 0.0;
                    m->max_val = total;
                    rm_format_bytes(val, 1, m->text_val, sizeof(m->text_val));
                }
#endif
                break;
            }
            case RM_M_UPTIME: {
                long s = (long)metrics->uptime_sec;
                long d = s / 86400; s %= 86400;
                long h = s / 3600; s %= 3600;
                long mn = s / 60;
                m->num_val = metrics->uptime_sec;
                if (d > 0) snprintf(m->text_val, sizeof(m->text_val), "%ldd %ldh %ldm", d, h, mn);
                else snprintf(m->text_val, sizeof(m->text_val), "%ldh %02ldm", h, mn);
                break;
            }
            case RM_M_NET_IN:
                m->num_val = metrics->net_in_bps;
                m->min_val = 0.0;
                if (!m->max_value_set) m->max_val = 10.0 * 1024.0 * 1024.0;
                rm_format_bytes(metrics->net_in_bps, 1, m->text_val, sizeof(m->text_val));
                strncat(m->text_val, "/s", sizeof(m->text_val) - strlen(m->text_val) - 1);
                break;
            case RM_M_NET_OUT:
                m->num_val = metrics->net_out_bps;
                m->min_val = 0.0;
                if (!m->max_value_set) m->max_val = 5.0 * 1024.0 * 1024.0;
                rm_format_bytes(metrics->net_out_bps, 1, m->text_val, sizeof(m->text_val));
                strncat(m->text_val, "/s", sizeof(m->text_val) - strlen(m->text_val) - 1);
                break;
            case RM_M_BATTERY:
                m->num_val = metrics->battery_present ? metrics->battery_pct : 100.0;
                m->min_val = 0.0;
                m->max_val = 100.0;
                if (metrics->battery_present)
                    snprintf(m->text_val, sizeof(m->text_val), "%.0f%%%s",
                             metrics->battery_pct, metrics->ac_online ? " ⚡" : "");
                else
                    copy_str(m->text_val, sizeof(m->text_val), "AC");
                break;
            case RM_M_CALC: {
                double v = rm_eval_expr(m->formula, skin);
                // Guard negative zero & fractional drift on remaining-time / countdown formulas
                int is_remain = (strcasestr(m->name, "Remain") != NULL);
                if (fabs(v) < 0.0001) v = 0.0;
                if (is_remain) {
                    if (v < 0.0) v = 0.0;
                    v = floor(v + 0.0001);
                }
                m->num_val = v;
                if (is_remain || fabs(v - round(v)) < 1e-4)
                    snprintf(m->text_val, sizeof(m->text_val), "%.0f", fabs(v) < 0.5 ? 0.0 : round(v));
                else
                    snprintf(m->text_val, sizeof(m->text_val), "%.1f", v);
                apply_substitutes(m, m->text_val, sizeof(m->text_val));
                break;
            }
            case RM_M_STRING:
                copy_str(m->text_val, sizeof(m->text_val), m->str_val);
                m->num_val = strtod(m->str_val, NULL);
                apply_substitutes(m, m->text_val, sizeof(m->text_val));
                break;
            case RM_M_MEDIA: {
                const char *pt = m->media_type[0] ? m->media_type : "Title";
                if (strcasecmp(pt, "Artist") == 0 || strcasecmp(pt, "ArtistName") == 0) {
                    copy_str(m->text_val, sizeof(m->text_val),
                             metrics->has_media && metrics->media_artist[0] ? metrics->media_artist : "—");
                } else if (strcasecmp(pt, "Album") == 0 || strcasecmp(pt, "AlbumName") == 0) {
                    copy_str(m->text_val, sizeof(m->text_val), metrics->media_album);
                } else if (strcasecmp(pt, "Status") == 0) {
                    copy_str(m->text_val, sizeof(m->text_val),
                             metrics->has_media ? metrics->media_status : "Stopped");
                } else if (strcasecmp(pt, "State") == 0 || strcasecmp(pt, "Playing") == 0) {
                    int st_code = 0;
                    if (metrics->has_media) {
                        if (strcasecmp(metrics->media_status, "Playing") == 0) st_code = 1;
                        else if (strcasecmp(metrics->media_status, "Paused") == 0) st_code = 2;
                    }
                    m->num_val = (double)st_code;
                    snprintf(m->text_val, sizeof(m->text_val), "%d", st_code);
                } else if (strcasecmp(pt, "Progress") == 0) {
                    m->num_val = metrics->media_progress * 100.0;
                    m->min_val = 0.0;
                    m->max_val = 100.0;
                    snprintf(m->text_val, sizeof(m->text_val), "%.0f%%", m->num_val);
                } else if (strcasecmp(pt, "Position") == 0) {
                    long s = (long)floor(fmax(0.0, metrics->media_pos_sec));
                    snprintf(m->text_val, sizeof(m->text_val), "%ld:%02ld", s / 60, s % 60);
                    m->num_val = (double)s;
                } else if (strcasecmp(pt, "Duration") == 0 || strcasecmp(pt, "Length") == 0) {
                    long s = (long)floor(fmax(0.0, metrics->media_len_sec));
                    snprintf(m->text_val, sizeof(m->text_val), "%ld:%02ld", s / 60, s % 60);
                    m->num_val = (double)s;
                } else if (strcasecmp(pt, "Cover") == 0) {
                    copy_str(m->text_val, sizeof(m->text_val), metrics->media_art_path);
                } else {
                    copy_str(m->text_val, sizeof(m->text_val),
                             metrics->has_media && metrics->media_title[0] ? metrics->media_title : "Nothing playing");
                }
                apply_substitutes(m, m->text_val, sizeof(m->text_val));
                break;
            }
            case RM_M_RECYCLE: {
                if (strcasecmp(m->recycle_type, "SIZE") == 0) {
                    m->num_val = metrics->trash_bytes;
                    rm_format_bytes(metrics->trash_bytes, 1, m->text_val, sizeof(m->text_val));
                } else {
                    m->num_val = (double)metrics->trash_count;
                    snprintf(m->text_val, sizeof(m->text_val), "%lld", (long long)metrics->trash_count);
                }
                m->min_val = 0.0;
                if (!m->max_value_set) m->max_val = 100.0;
                apply_substitutes(m, m->text_val, sizeof(m->text_val));
                break;
            }
            case RM_M_SYSINFO: {
                const char *st = m->sysinfo_type;
                if (strcasecmp(st, "HOST_NAME") == 0 || strcasecmp(st, "COMPUTER_NAME") == 0)
                    copy_str(m->text_val, sizeof(m->text_val), metrics->host_name);
                else if (strcasecmp(st, "USER_NAME") == 0)
                    copy_str(m->text_val, sizeof(m->text_val), metrics->user_name);
                else if (strcasecmp(st, "OS_VERSION") == 0)
                    copy_str(m->text_val, sizeof(m->text_val), metrics->os_version);
                else if (strcasecmp(st, "IP_ADDRESS") == 0)
                    copy_str(m->text_val, sizeof(m->text_val), metrics->ip_address[0] ? metrics->ip_address : "—");
                else if (strcasecmp(st, "SCREEN_WIDTH") == 0 || strcasecmp(st, "WORK_AREA_WIDTH") == 0) {
                    m->num_val = (double)screen_w;
                    snprintf(m->text_val, sizeof(m->text_val), "%d", screen_w);
                } else if (strcasecmp(st, "SCREEN_HEIGHT") == 0 || strcasecmp(st, "WORK_AREA_HEIGHT") == 0) {
                    m->num_val = (double)screen_h;
                    snprintf(m->text_val, sizeof(m->text_val), "%d", screen_h);
                } else if (strcasecmp(st, "SCREEN_SIZE") == 0) {
                    snprintf(m->text_val, sizeof(m->text_val), "%dx%d", screen_w, screen_h);
                } else {
                    copy_str(m->text_val, sizeof(m->text_val), metrics->os_version);
                }
                apply_substitutes(m, m->text_val, sizeof(m->text_val));
                break;
            }
            case RM_M_LOOP: {
                if (!m->loop_done) {
                    double step = fabs(m->loop_step) > 1e-9 ? m->loop_step : 1.0;
                    m->loop_cur += step;
                    if ((step > 0 && m->loop_cur > m->loop_end) ||
                        (step < 0 && m->loop_cur < m->loop_end)) {
                        if (m->loop_count == 1) { m->loop_cur = m->loop_end; m->loop_done = 1; }
                        else { m->loop_cur = m->loop_start; }
                    }
                }
                m->num_val = m->loop_cur;
                m->min_val = m->loop_start < m->loop_end ? m->loop_start : m->loop_end;
                m->max_val = m->loop_start > m->loop_end ? m->loop_start : m->loop_end;
                snprintf(m->text_val, sizeof(m->text_val), "%.0f", m->loop_cur);
                break;
            }
            case RM_M_AUDIO: {
                double v = metrics->audio_rms;
                if (strcasecmp(m->audio_type, "Band") == 0 || strcasecmp(m->audio_type, "FFT") == 0) {
                    int b = m->audio_band;
                    if (b < 0) b = 0;
                    if (b >= RM_MAX_AUDIO_BANDS) b = RM_MAX_AUDIO_BANDS - 1;
                    v = metrics->audio_bands[b];
                }
                if (v < 0.0) v = 0.0;
                if (v > 1.0) v = 1.0;
                m->num_val = v;
                m->min_val = 0.0;
                m->max_val = 1.0;
                snprintf(m->text_val, sizeof(m->text_val), "%.2f", v);
                break;
            }
            case RM_M_WEBPARSER: {
                if (m->wp_result[0]) {
                    copy_str(m->text_val, sizeof(m->text_val), m->wp_result);
                    m->num_val = strtod(m->wp_result, NULL);
                    apply_substitutes(m, m->text_val, sizeof(m->text_val));
                }
                break;
            }
            case RM_M_HWMON: {
                double v = metrics->cpu_temp_c;
                const char *st = m->sensor_type;
                if (strcasecmp(st, "gpu_temp") == 0) v = metrics->gpu_temp_c;
                else if (strcasecmp(st, "gpu_load") == 0) v = metrics->gpu_load_pct;
                else if (strcasecmp(st, "fan") == 0 && metrics->num_fans > 0) {
                    int fi = m->sensor_index >= 0 && m->sensor_index < metrics->num_fans ? m->sensor_index : 0;
                    v = metrics->fan_rpm[fi];
                }
                m->num_val = v;
                m->min_val = 0.0;
                if (!m->max_value_set) m->max_val = (strcasecmp(st, "fan") == 0) ? 5000.0 : 100.0;
                snprintf(m->text_val, sizeof(m->text_val), "%.0f", v);
                apply_substitutes(m, m->text_val, sizeof(m->text_val));
                break;
            }
            case RM_M_FOLDERINFO: {
                if (strcasecmp(m->folder_type, "FolderSize") == 0) {
                    rm_format_bytes(m->num_val, 1, m->text_val, sizeof(m->text_val));
                } else {
                    snprintf(m->text_val, sizeof(m->text_val), "%.0f", m->num_val);
                }
                apply_substitutes(m, m->text_val, sizeof(m->text_val));
                break;
            }
            case RM_M_PING: {
                m->num_val = m->ping_ms;
                m->min_val = 0.0;
                if (!m->max_value_set) m->max_val = 500.0;
                if (m->ping_ms >= 0.0)
                    snprintf(m->text_val, sizeof(m->text_val), "%.0f ms", m->ping_ms);
                else
                    copy_str(m->text_val, sizeof(m->text_val), "—");
                apply_substitutes(m, m->text_val, sizeof(m->text_val));
                break;
            }
            case RM_M_QUOTE: {
                if (m->quote_cur[0]) {
                    copy_str(m->text_val, sizeof(m->text_val), m->quote_cur);
                    apply_substitutes(m, m->text_val, sizeof(m->text_val));
                }
                break;
            }
            case RM_M_CHAMELEON: {
                if (metrics->has_wall_color) {
                    snprintf(m->text_val, sizeof(m->text_val), "%d,%d,%d",
                             metrics->wall_r, metrics->wall_g, metrics->wall_b);
                    m->num_val = (double)((metrics->wall_r << 16) | (metrics->wall_g << 8) | metrics->wall_b);
                } else {
                    copy_str(m->text_val, sizeof(m->text_val), "122,184,255");
                }
                break;
            }
            case RM_M_TOP: {
                const RmTopProc *list = m->top_by_mem ? metrics->top_mem : metrics->top_cpu;
                int cnt = m->top_by_mem ? metrics->num_top_mem : metrics->num_top_cpu;
                int idx = m->top_index - 1;
                if (idx >= 0 && idx < cnt) {
                    const RmTopProc *tp = &list[idx];
                    if (m->top_field == 1) {
                        m->num_val = tp->cpu_pct;
                        snprintf(m->text_val, sizeof(m->text_val), "%.1f", tp->cpu_pct);
                    } else if (m->top_field == 2) {
                        m->num_val = tp->mem_pct;
                        snprintf(m->text_val, sizeof(m->text_val), "%.1f", tp->mem_pct);
                    } else if (m->top_field == 3) {
                        m->num_val = (double)tp->pid;
                        snprintf(m->text_val, sizeof(m->text_val), "%d", tp->pid);
                    } else {
                        copy_str(m->text_val, sizeof(m->text_val), tp->name);
                    }
                } else {
                    copy_str(m->text_val, sizeof(m->text_val), "—");
                    m->num_val = 0.0;
                }
                break;
            }
            default:
                break;
        }
    }

    // Re-evaluate DynamicVariables colors + Image Path+MeasureName + histogram/line samples
    for (int i = 0; i < skin->num_meters; i++) {
        RmMeter *mt = &skin->meters[i];
        if (mt->kind == RM_T_IMAGE && mt->image_dir[0] && mt->num_measures > 0 && !mt->image_expr[0]) {
            const RmMeasure *im = find_measure_const(skin, mt->measure_names[0]);
            if (im && im->text_val[0] && strstr(im->text_val, "..") == NULL) {
                char dir_clean[RM_MAX_LONG];
                copy_str(dir_clean, sizeof(dir_clean), mt->image_dir);
                size_t dl = strlen(dir_clean);
                while (dl > 1 && dir_clean[dl - 1] == '/') dir_clean[--dl] = '\0';
                char cand[RM_MAX_LONG];
                snprintf(cand, sizeof(cand), "%s/%s.png", dir_clean, im->text_val);
                struct stat ist;
                if (rm_stat_utf8(cand, &ist) == 0) {
                    copy_str(mt->image_path, sizeof(mt->image_path), cand);
                } else {
                    char want[160];
                    snprintf(want, sizeof(want), "%s.png", im->text_val);
#ifndef _WIN32
                    GDir *d = g_dir_open(dir_clean, 0, NULL);
                    if (d) {
                        const gchar *fn;
                        while ((fn = g_dir_read_name(d)) != NULL) {
                            if (strcasecmp(fn, want) == 0) {
                                snprintf(mt->image_path, sizeof(mt->image_path), "%s/%s", dir_clean, fn);
                                break;
                            }
                        }
                        g_dir_close(d);
                    }
#else
                    copy_str(mt->image_path, sizeof(mt->image_path), cand);
#endif
                }
            }
        }
        if (mt->dynamic_vars) {
            if (mt->font_color_expr[0]) {
                char buf[RM_MAX_LONG];
                expand_vars(skin, mt->font_color_expr, buf, sizeof(buf));
                rm_parse_color(buf, &mt->font_color);
            }
            if (mt->solid_color_expr[0]) {
                char buf[RM_MAX_LONG];
                expand_vars(skin, mt->solid_color_expr, buf, sizeof(buf));
                if (rm_parse_color(buf, &mt->solid_color) == 0) mt->has_solid = 1;
            }
        }
        if ((mt->kind == RM_T_HISTOGRAM || mt->kind == RM_T_LINE) && mt->num_measures > 0) {
            for (int k = 0; k < mt->num_measures && k < 4; k++) {
                const RmMeasure *m = find_measure_const(skin, mt->measure_names[k]);
                double frac = 0.0;
                if (m) {
                    double range = m->max_val - m->min_val;
                    frac = (range > 1e-9) ? (m->num_val - m->min_val) / range : 0.0;
                    if (frac < 0.0) frac = 0.0;
                    if (frac > 1.0) frac = 1.0;
                }
                mt->hist_multi[k][mt->hist_head] = frac;
                if (k == 0) mt->hist[mt->hist_head] = frac;
            }
            mt->hist_head = (mt->hist_head + 1) % RM_HIST_LEN;
            if (mt->hist_count < RM_HIST_LEN) mt->hist_count++;
        }
    }
}
