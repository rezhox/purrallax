// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include "rainmeter_ini.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>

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

static const char *get_var(const RmSkin *skin, const char *key) {
    for (int i = 0; i < skin->num_vars; i++) {
        if (strcasecmp(skin->vars[i].key, key) == 0) return skin->vars[i].val;
    }
    return NULL;
}

// Convert UTF-8 or UTF-16LE/BE (common in Windows Rainmeter .ini files) to UTF-8.
static char *read_file_utf8(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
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
    if (out_len) *out_len = nr;
    return (char *)raw;
}

static void expand_vars(const RmSkin *skin, const char *in, char *out, size_t out_sz) {
    char tmp[RM_MAX_LONG];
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

static double expr_primary(ExprCtx *c) {
    expr_ws(c);
    if (*c->p == '(') {
        c->p++;
        double v = expr_add(c);
        expr_ws(c);
        if (*c->p == ')') c->p++;
        return v;
    }
    if (*c->p == '-') { c->p++; return -expr_primary(c); }
    if (*c->p == '+') { c->p++; return expr_primary(c); }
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
        // Math functions used in Rainmeter Calc formulas (Trunc, Floor, Ceil, Round, Abs, Min, Max)
        if (*c->p == '(') {
            c->p++;
            double arg1 = expr_add(c);
            double arg2 = 0.0;
            int has2 = 0;
            expr_ws(c);
            if (*c->p == ',') { c->p++; arg2 = expr_add(c); has2 = 1; expr_ws(c); }
            if (*c->p == ')') c->p++;
            if (strcasecmp(name, "Trunc") == 0) return trunc(arg1);
            if (strcasecmp(name, "Floor") == 0) return floor(arg1);
            if (strcasecmp(name, "Ceil") == 0) return ceil(arg1);
            if (strcasecmp(name, "Round") == 0) return round(arg1);
            if (strcasecmp(name, "Abs") == 0) return fabs(arg1);
            if (strcasecmp(name, "Min") == 0 && has2) return arg1 < arg2 ? arg1 : arg2;
            if (strcasecmp(name, "Max") == 0 && has2) return arg1 > arg2 ? arg1 : arg2;
            return arg1;
        }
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
                const RmMeasure *m = find_measure_const(skin, mname);
                if (m) {
                    // Use text_val when non-empty & non-pure-number if caller wants image path,
                    // otherwise num_val inside arithmetic expressions (detected by surrounding * / + -).
                    int prev_op = (i > 0 && (in[i - 1] == '(' || in[i - 1] == '*' || in[i - 1] == '/' || in[i - 1] == '+' || in[i - 1] == '-'));
                    int next_op = (end[1] == '*' || end[1] == '/' || end[1] == '+' || end[1] == '-' || end[1] == ')');
                    char rep[RM_MAX_STR];
                    if (prev_op || next_op) {
                        snprintf(rep, sizeof(rep), "%.6f", m->num_val);
                    } else {
                        copy_str(rep, sizeof(rep), m->text_val[0] ? m->text_val : "0");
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
    return expr_add(&ctx);
}

static void resolve_rel_path(const char *base_dir, const char *rel, char *out, size_t out_sz) {
    if (!rel || !*rel) { out[0] = '\0'; return; }
    // Convert Windows backslashes safely
    char norm[RM_MAX_LONG];
    size_t n = 0;
    for (size_t i = 0; rel[i] && n + 1 < sizeof(norm); i++) {
        norm[n++] = (rel[i] == '\\') ? '/' : rel[i];
    }
    norm[n] = '\0';
    if (norm[0] == '/') {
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
    for (int i = 0; i < ms->num_subs; i++) {
        const char *f = ms->subs[i].from;
        const char *t = ms->subs[i].to;
        if (ms->regexp_sub) {
            // Common Rainmeter zero-pad regex: "^(.)$":"0\1"
            if (strcmp(f, "^(.)$") == 0 && strcmp(t, "0\\1") == 0 && strlen(text) == 1) {
                char buf[RM_MAX_STR];
                snprintf(buf, sizeof(buf), "0%s", text);
                copy_str(text, sz, buf);
                return;
            }
        } else {
            if (strcmp(text, f) == 0) {
                copy_str(text, sz, t);
                return;
            }
        }
    }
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
}

static void apply_kv(RmSkin *skin, const char *sec, const char *key, const char *raw_val,
                     int screen_w, int screen_h, int depth) {
    char val[RM_MAX_LONG];
    expand_vars(skin, raw_val, val, sizeof(val));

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
        if (strcasecmp(key, "Format") == 0) copy_str(ms->format, sizeof(ms->format), val);
        else if (strcasecmp(key, "Formula") == 0) copy_str(ms->formula, sizeof(ms->formula), val);
        else if (strcasecmp(key, "String") == 0) copy_str(ms->str_val, sizeof(ms->str_val), val);
        else if (strcasecmp(key, "Drive") == 0) copy_str(ms->drive, sizeof(ms->drive), val);
        else if (strcasecmp(key, "Processor") == 0) ms->cpu_index = atoi(val);
        else if (strcasecmp(key, "InvertMeasure") == 0) ms->invert = atoi(val) != 0;
        else if (strcasecmp(key, "Total") == 0) ms->total = atoi(val) != 0;
        else if (strcasecmp(key, "MinValue") == 0) ms->min_val = strtod(val, NULL);
        else if (strcasecmp(key, "MaxValue") == 0) { ms->max_val = strtod(val, NULL); ms->max_value_set = 1; }
        else if (strcasecmp(key, "Plugin") == 0) {
            copy_str(ms->raw_plugin, sizeof(ms->raw_plugin), val);
            if (strcasecmp(val, "WebNowPlaying") == 0 || strcasecmp(val, "NowPlaying") == 0) {
                ms->kind = RM_M_MEDIA;
            } else {
                ms->kind = RM_M_UNSUPPORTED;
                char note[96];
                snprintf(note, sizeof(note), "Plugin=%s", val);
                add_unsupported(skin, note);
            }
        } else if (strcasecmp(key, "PlayerType") == 0) {
            copy_str(ms->media_type, sizeof(ms->media_type), val);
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
        else if (strcasecmp(val, "Bar") == 0) mt->kind = RM_T_BAR;
        else if (strcasecmp(val, "Roundline") == 0) mt->kind = RM_T_ROUNDLINE;
        else if (strcasecmp(val, "Histogram") == 0) mt->kind = RM_T_HISTOGRAM;
        else if (strcasecmp(val, "Shape") == 0) mt->kind = RM_T_SHAPE;
        else if (strcasecmp(val, "Image") == 0) mt->kind = RM_T_IMAGE;
        return;
    }

    if (!mt) return;

    if (strcasecmp(key, "X") == 0) { mt->has_x = 1; copy_str(mt->x_expr, sizeof(mt->x_expr), val); }
    else if (strcasecmp(key, "Y") == 0) { mt->has_y = 1; copy_str(mt->y_expr, sizeof(mt->y_expr), val); }
    else if (strcasecmp(key, "W") == 0) { mt->has_w = 1; mt->w = rm_eval_expr(val, skin); }
    else if (strcasecmp(key, "H") == 0) { mt->has_h = 1; mt->h = rm_eval_expr(val, skin); }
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
    } else if (strcasecmp(key, "Text") == 0) copy_str(mt->text, sizeof(mt->text), val);
    else if (strcasecmp(key, "Prefix") == 0) copy_str(mt->prefix, sizeof(mt->prefix), val);
    else if (strcasecmp(key, "Postfix") == 0) copy_str(mt->postfix, sizeof(mt->postfix), val);
    else if (strcasecmp(key, "FontFace") == 0) copy_str(mt->font_face, sizeof(mt->font_face), val);
    else if (strcasecmp(key, "FontSize") == 0) {
        double fs = rm_eval_expr(val, skin);
        if (fs >= 4.0 && fs <= 240.0) mt->font_size = fs;
    } else if (strcasecmp(key, "FontColor") == 0) rm_parse_color(val, &mt->font_color);
    else if (strcasecmp(key, "StringStyle") == 0) {
        mt->bold = strcasestr(val, "Bold") != NULL;
        mt->italic = strcasestr(val, "Italic") != NULL;
    } else if (strncasecmp(key, "InlineSetting", 13) == 0) {
        if (strncasecmp(val, "CharacterSpacing", 16) == 0) {
            const char *bar = strchr(val, '|');
            if (bar) {
                bar++;
                const char *bar2 = strchr(bar, '|');
                char expr[64];
                if (bar2) {
                    size_t en = (size_t)(bar2 - bar);
                    if (en >= sizeof(expr)) en = sizeof(expr) - 1;
                    memcpy(expr, bar, en);
                    expr[en] = '\0';
                } else {
                    copy_str(expr, sizeof(expr), bar);
                }
                mt->char_spacing = rm_eval_expr(expr, skin);
            }
        }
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
    else if (strcasecmp(key, "ClipString") == 0) mt->clip_string = atoi(val) != 0;
    else if (strcasecmp(key, "SolidColor") == 0) {
        if (rm_parse_color(val, &mt->solid_color) == 0) mt->has_solid = 1;
    } else if (strcasecmp(key, "CornerRadius") == 0) mt->corner_radius = atoi(val);
    else if (strcasecmp(key, "BarColor") == 0) {
        if (rm_parse_color(val, &mt->bar_color) == 0) mt->has_bar_color = 1;
    } else if (strcasecmp(key, "BarOrientation") == 0) {
        mt->bar_vertical = (strcasecmp(val, "Vertical") == 0);
    } else if (strcasecmp(key, "Flip") == 0) mt->bar_flip = atoi(val) != 0;
    else if (strcasecmp(key, "StartAngle") == 0) mt->start_angle = rm_eval_expr(val, skin);
    else if (strcasecmp(key, "RotationAngle") == 0) mt->rotation_angle = rm_eval_expr(val, skin);
    else if (strcasecmp(key, "LineLength") == 0) mt->line_length = rm_eval_expr(val, skin);
    else if (strcasecmp(key, "LineStart") == 0) mt->line_start = rm_eval_expr(val, skin);
    else if (strcasecmp(key, "LineWidth") == 0) mt->line_width = rm_eval_expr(val, skin);
    else if (strcasecmp(key, "LineColor") == 0) rm_parse_color(val, &mt->line_color);
    else if (strcasecmp(key, "Solid") == 0) mt->solid_round = atoi(val) != 0;
    else if (strcasecmp(key, "PrimaryColor") == 0) rm_parse_color(val, &mt->primary_color);
    else if (strcasecmp(key, "Shape") == 0 || (strncasecmp(key, "Shape", 5) == 0 && isdigit((unsigned char)key[5]))) {
        int si = (key[5] == '\0') ? 0 : (atoi(key + 5) - 1);
        if (si >= 0 && si < RM_MAX_SHAPES) {
            copy_str(mt->shape_specs[si], sizeof(mt->shape_specs[0]), val);
            if (si + 1 > mt->num_shapes) mt->num_shapes = si + 1;
        }
    } else if (strcasecmp(key, "ImageName") == 0) {
        copy_str(mt->image_expr, sizeof(mt->image_expr), val);
        if (val[0] != '[' && strstr(val, "..") == NULL)
            resolve_rel_path(skin->skin_dir, val, mt->image_path, sizeof(mt->image_path));
    } else if (strcasecmp(key, "ImageTint") == 0) {
        if (rm_parse_color(val, &mt->image_tint) == 0) mt->has_tint = 1;
    } else if (strcasecmp(key, "LeftMouseUpAction") == 0) {
        copy_str(mt->mouse_action, sizeof(mt->mouse_action), val);
        if (strcasestr(val, "SetPosition")) mt->action_kind = 7;
        else if (strcasestr(val, "Previous")) mt->action_kind = 1;
        else if (strcasestr(val, "Next")) mt->action_kind = 2;
        else if (strcasestr(val, "PlayPause")) mt->action_kind = 3;
        else if (strcasestr(val, "Pause")) mt->action_kind = 5;
        else if (strcasestr(val, "Play")) mt->action_kind = 4;
        else if (strcasestr(val, "Stop")) mt->action_kind = 6;
    } else if (strcasecmp(key, "ImageAlpha") == 0) {
        double a = strtod(val, NULL);
        mt->image_alpha = (a > 1.0) ? (a / 255.0) : a;
        if (mt->image_alpha < 0.0) mt->image_alpha = 0.0;
        if (mt->image_alpha > 1.0) mt->image_alpha = 1.0;
    } else if (strcasecmp(key, "PreserveAspectRatio") == 0) mt->preserve_aspect = atoi(val) != 0;
}

int rm_load_skin(const char *ini_path, int screen_w, int screen_h, RmSkin *out) {
    if (!ini_path || !out) return -1;
    struct stat st;
    if (stat(ini_path, &st) != 0) return -1;

    memset(out, 0, sizeof(*out));
    copy_str(out->skin_path, sizeof(out->skin_path), ini_path);
    out->mtime = st.st_mtime;
    out->update_ms = 1000;

    // Derive skin directory
    const char *slash = strrchr(ini_path, '/');
    if (slash) {
        size_t dn = (size_t)(slash - ini_path);
        if (dn >= sizeof(out->skin_dir)) dn = sizeof(out->skin_dir) - 1;
        memcpy(out->skin_dir, ini_path, dn);
        out->skin_dir[dn] = '\0';
        copy_str(out->meta_name, sizeof(out->meta_name), slash + 1);
    } else {
        copy_str(out->skin_dir, sizeof(out->skin_dir), ".");
        copy_str(out->meta_name, sizeof(out->meta_name), ini_path);
    }

    // Built-in Rainmeter variables (including #@# -> nearest @Resources/ folder)
    char buf[RM_MAX_LONG];
    set_var(out, "CURRENTPATH", out->skin_dir);
    set_var(out, "CURRENTFILE", ini_path);
    {
        char probe[RM_MAX_LONG];
        copy_str(probe, sizeof(probe), out->skin_dir);
        for (int up = 0; up < 4; up++) {
            char cand[RM_MAX_LONG];
            struct stat rst;
            snprintf(cand, sizeof(cand), "%s/@Resources", probe);
            if (stat(cand, &rst) == 0 && S_ISDIR(rst.st_mode)) {
                snprintf(buf, sizeof(buf), "%s/", cand);
                set_var(out, "@", buf);
                snprintf(buf, sizeof(buf), "%s/", probe);
                set_var(out, "ROOTCONFIGPATH", buf);
                break;
            }
            char *sl = strrchr(probe, '/');
            if (!sl || sl == probe) break;
            *sl = '\0';
        }
    }
    snprintf(buf, sizeof(buf), "%d", screen_w > 0 ? screen_w : 1920);
    set_var(out, "SCREENAREAWIDTH", buf);
    set_var(out, "WORKAREAWIDTH", buf);
    snprintf(buf, sizeof(buf), "%d", screen_h > 0 ? screen_h : 1080);
    set_var(out, "SCREENAREAHEIGHT", buf);
    set_var(out, "WORKAREAHEIGHT", buf);

    parse_ini_file(out, ini_path, screen_w, screen_h, 0);

    // Strip .ini suffix if Metadata Name wasn't supplied
    char *dot = strrchr(out->meta_name, '.');
    if (dot && strcasecmp(dot, ".ini") == 0) *dot = '\0';
    return 0;
}

const RmMeasure *rm_find_measure(const RmSkin *skin, const char *name) {
    return find_measure_const(skin, name);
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
    (void)screen_w;
    (void)screen_h;
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);

    for (int i = 0; i < skin->num_measures; i++) {
        RmMeasure *m = &skin->measures[i];
        switch (m->kind) {
            case RM_M_TIME: {
                const char *fmt = m->format[0] ? m->format : "%H:%M";
                strftime(m->text_val, sizeof(m->text_val), fmt, &tmv);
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
                // Guard negative zero on remaining-time countdown formulas
                if (fabs(v) < 0.0001) v = 0.0;
                if (v < 0.0 && strcasestr(m->name, "Remain")) v = 0.0;
                m->num_val = v;
                if (fabs(v - round(v)) < 1e-4)
                    snprintf(m->text_val, sizeof(m->text_val), "%.0f", round(v));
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
                if (strcasecmp(pt, "Artist") == 0) {
                    copy_str(m->text_val, sizeof(m->text_val),
                             metrics->has_media && metrics->media_artist[0] ? metrics->media_artist : "—");
                } else if (strcasecmp(pt, "Album") == 0) {
                    copy_str(m->text_val, sizeof(m->text_val), metrics->media_album);
                } else if (strcasecmp(pt, "Status") == 0) {
                    copy_str(m->text_val, sizeof(m->text_val),
                             metrics->has_media ? metrics->media_status : "Stopped");
                } else if (strcasecmp(pt, "State") == 0) {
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
                    long s = (long)metrics->media_pos_sec;
                    snprintf(m->text_val, sizeof(m->text_val), "%ld:%02ld", s / 60, s % 60);
                    m->num_val = (double)s;
                } else if (strcasecmp(pt, "Duration") == 0) {
                    long s = (long)metrics->media_len_sec;
                    snprintf(m->text_val, sizeof(m->text_val), "%ld:%02ld", s / 60, s % 60);
                    m->num_val = (double)s;
                } else {
                    copy_str(m->text_val, sizeof(m->text_val),
                             metrics->has_media && metrics->media_title[0] ? metrics->media_title : "Nothing playing");
                }
                apply_substitutes(m, m->text_val, sizeof(m->text_val));
                break;
            }
            default:
                break;
        }
    }

    // Push histogram samples
    for (int i = 0; i < skin->num_meters; i++) {
        RmMeter *mt = &skin->meters[i];
        if (mt->kind == RM_T_HISTOGRAM && mt->num_measures > 0) {
            const RmMeasure *m = find_measure_const(skin, mt->measure_names[0]);
            if (m) {
                double range = m->max_val - m->min_val;
                double frac = (range > 1e-9) ? (m->num_val - m->min_val) / range : 0.0;
                if (frac < 0.0) frac = 0.0;
                if (frac > 1.0) frac = 1.0;
                mt->hist[mt->hist_head] = frac;
                mt->hist_head = (mt->hist_head + 1) % RM_HIST_LEN;
                if (mt->hist_count < RM_HIST_LEN) mt->hist_count++;
            }
        }
    }
}
