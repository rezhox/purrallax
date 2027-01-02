// SPDX-License-Identifier: MIT
// Sandboxed Conky Cairo + Lua 5.4.7 draw-hook bridge for Purrallax (Linux).
#define _GNU_SOURCE
#include "conky_cairo_lua.h"
#include "rm_draw2d.h"

#include "lua/lauxlib.h"
#include "lua/lua.h"
#include "lua/lualib.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

struct ConkyLuaCtx {
    lua_State *L;
    char hook[64];
    char base_dir[1024];
    cairo_t *active_cr;
    RmDraw2DOps ops;
    const RmMetrics *active_metrics;
};

static ConkyLuaCtx *g_cur_ctx = NULL;

static void ck_hook_limit(lua_State *L, lua_Debug *ar) {
    (void)ar;
    luaL_error(L, "conky lua draw hook exceeded instruction limit");
}

static RmDraw2DOps *cur_ops(void) {
    return (g_cur_ctx && g_cur_ctx->ops.ctx) ? &g_cur_ctx->ops : NULL;
}

/* Cairo RmDraw2DOps backend (Linux) */
static void c2d_save(void *c) { cairo_save((cairo_t *)c); }
static void c2d_restore(void *c) { cairo_restore((cairo_t *)c); }
static void c2d_new_path(void *c) { cairo_new_path((cairo_t *)c); }
static void c2d_close_path(void *c) { cairo_close_path((cairo_t *)c); }
static void c2d_stroke(void *c) { cairo_stroke((cairo_t *)c); }
static void c2d_stroke_preserve(void *c) { cairo_stroke_preserve((cairo_t *)c); }
static void c2d_fill(void *c) { cairo_fill((cairo_t *)c); }
static void c2d_fill_preserve(void *c) { cairo_fill_preserve((cairo_t *)c); }
static void c2d_translate(void *c, double x, double y) { cairo_translate((cairo_t *)c, x, y); }
static void c2d_rotate(void *c, double a) { cairo_rotate((cairo_t *)c, a); }
static void c2d_scale(void *c, double sx, double sy) { cairo_scale((cairo_t *)c, sx, sy); }
static void c2d_rgba(void *c, double r, double g, double b, double a) { cairo_set_source_rgba((cairo_t *)c, r, g, b, a); }
static void c2d_lw(void *c, double w) { cairo_set_line_width((cairo_t *)c, w); }
static void c2d_cap(void *c, int cap) {
    cairo_line_cap_t cc = (cap == RM_LINE_CAP_ROUND) ? CAIRO_LINE_CAP_ROUND
                        : (cap == RM_LINE_CAP_SQUARE ? CAIRO_LINE_CAP_SQUARE : CAIRO_LINE_CAP_BUTT);
    cairo_set_line_cap((cairo_t *)c, cc);
}
static void c2d_arc(void *c, double x, double y, double r, double a0, double a1) { cairo_arc((cairo_t *)c, x, y, r, a0, a1); }
static void c2d_arc_neg(void *c, double x, double y, double r, double a0, double a1) { cairo_arc_negative((cairo_t *)c, x, y, r, a0, a1); }
static void c2d_move_to(void *c, double x, double y) { cairo_move_to((cairo_t *)c, x, y); }
static void c2d_line_to(void *c, double x, double y) { cairo_line_to((cairo_t *)c, x, y); }
static void c2d_curve_to(void *c, double x1, double y1, double x2, double y2, double x3, double y3) {
    cairo_curve_to((cairo_t *)c, x1, y1, x2, y2, x3, y3);
}
static void c2d_rect(void *c, double x, double y, double w, double h) { cairo_rectangle((cairo_t *)c, x, y, w, h); }
static void c2d_font(void *c, const char *fam, int sl, int wt) {
    cairo_select_font_face((cairo_t *)c, fam,
                           sl ? CAIRO_FONT_SLANT_ITALIC : CAIRO_FONT_SLANT_NORMAL,
                           wt ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
}
static void c2d_fsize(void *c, double sz) { cairo_set_font_size((cairo_t *)c, sz); }
static void c2d_text(void *c, const char *s) {
    cairo_show_text((cairo_t *)c, s);
    cairo_new_path((cairo_t *)c);
}

static void init_cairo_ops(RmDraw2DOps *ops, cairo_t *cr) {
    ops->ctx = cr;
    ops->save = c2d_save;
    ops->restore = c2d_restore;
    ops->new_path = c2d_new_path;
    ops->close_path = c2d_close_path;
    ops->stroke = c2d_stroke;
    ops->stroke_preserve = c2d_stroke_preserve;
    ops->fill = c2d_fill;
    ops->fill_preserve = c2d_fill_preserve;
    ops->translate = c2d_translate;
    ops->rotate = c2d_rotate;
    ops->scale = c2d_scale;
    ops->set_source_rgba = c2d_rgba;
    ops->set_line_width = c2d_lw;
    ops->set_line_cap = c2d_cap;
    ops->arc = c2d_arc;
    ops->arc_negative = c2d_arc_neg;
    ops->move_to = c2d_move_to;
    ops->line_to = c2d_line_to;
    ops->curve_to = c2d_curve_to;
    ops->rectangle = c2d_rect;
    ops->select_font_face = c2d_font;
    ops->set_font_size = c2d_fsize;
    ops->show_text = c2d_text;
}

// --- Conky surface/context shims routed through shared RmDraw2DOps ---
static int l_cairo_xlib_surface_create(lua_State *L) { lua_pushlightuserdata(L, (void *)1); return 1; }
static int l_cairo_surface_destroy(lua_State *L) { (void)L; return 0; }
static int l_cairo_create(lua_State *L) { lua_pushlightuserdata(L, cur_ops()); return 1; }
static int l_cairo_destroy(lua_State *L) { (void)L; return 0; }

// --- Backend-agnostic 2D drawing bindings ---
static int l_cairo_save(lua_State *L) { (void)L; RmDraw2DOps *o = cur_ops(); if (o) o->save(o->ctx); return 0; }
static int l_cairo_restore(lua_State *L) { (void)L; RmDraw2DOps *o = cur_ops(); if (o) o->restore(o->ctx); return 0; }
static int l_cairo_new_path(lua_State *L) { (void)L; RmDraw2DOps *o = cur_ops(); if (o) o->new_path(o->ctx); return 0; }
static int l_cairo_close_path(lua_State *L) { (void)L; RmDraw2DOps *o = cur_ops(); if (o) o->close_path(o->ctx); return 0; }
static int l_cairo_stroke(lua_State *L) { (void)L; RmDraw2DOps *o = cur_ops(); if (o) o->stroke(o->ctx); return 0; }
static int l_cairo_stroke_preserve(lua_State *L) { (void)L; RmDraw2DOps *o = cur_ops(); if (o) o->stroke_preserve(o->ctx); return 0; }
static int l_cairo_fill(lua_State *L) { (void)L; RmDraw2DOps *o = cur_ops(); if (o) o->fill(o->ctx); return 0; }
static int l_cairo_fill_preserve(lua_State *L) { (void)L; RmDraw2DOps *o = cur_ops(); if (o) o->fill_preserve(o->ctx); return 0; }

static int l_cairo_translate(lua_State *L) {
    RmDraw2DOps *o = cur_ops();
    if (o) o->translate(o->ctx, luaL_optnumber(L, 2, 0), luaL_optnumber(L, 3, 0));
    return 0;
}
static int l_cairo_rotate(lua_State *L) {
    RmDraw2DOps *o = cur_ops();
    if (o) o->rotate(o->ctx, luaL_optnumber(L, 2, 0));
    return 0;
}
static int l_cairo_scale(lua_State *L) {
    RmDraw2DOps *o = cur_ops();
    if (o) o->scale(o->ctx, luaL_optnumber(L, 2, 1), luaL_optnumber(L, 3, 1));
    return 0;
}
static int l_cairo_set_source_rgba(lua_State *L) {
    RmDraw2DOps *o = cur_ops();
    if (o) o->set_source_rgba(o->ctx, luaL_optnumber(L, 2, 1), luaL_optnumber(L, 3, 1),
                              luaL_optnumber(L, 4, 1), luaL_optnumber(L, 5, 1));
    return 0;
}
static int l_cairo_set_source_rgb(lua_State *L) {
    RmDraw2DOps *o = cur_ops();
    if (o) o->set_source_rgba(o->ctx, luaL_optnumber(L, 2, 1), luaL_optnumber(L, 3, 1),
                              luaL_optnumber(L, 4, 1), 1.0);
    return 0;
}
static int l_cairo_set_line_width(lua_State *L) {
    RmDraw2DOps *o = cur_ops();
    if (o) o->set_line_width(o->ctx, luaL_optnumber(L, 2, 1));
    return 0;
}
static int l_cairo_set_line_cap(lua_State *L) {
    RmDraw2DOps *o = cur_ops();
    if (o) o->set_line_cap(o->ctx, (int)luaL_optinteger(L, 2, RM_LINE_CAP_BUTT));
    return 0;
}
static int l_cairo_arc(lua_State *L) {
    RmDraw2DOps *o = cur_ops();
    if (o) o->arc(o->ctx, luaL_optnumber(L, 2, 0), luaL_optnumber(L, 3, 0),
                  luaL_optnumber(L, 4, 0), luaL_optnumber(L, 5, 0), luaL_optnumber(L, 6, 0));
    return 0;
}
static int l_cairo_arc_negative(lua_State *L) {
    RmDraw2DOps *o = cur_ops();
    if (o) o->arc_negative(o->ctx, luaL_optnumber(L, 2, 0), luaL_optnumber(L, 3, 0),
                           luaL_optnumber(L, 4, 0), luaL_optnumber(L, 5, 0), luaL_optnumber(L, 6, 0));
    return 0;
}
static int l_cairo_move_to(lua_State *L) {
    RmDraw2DOps *o = cur_ops();
    if (o) o->move_to(o->ctx, luaL_optnumber(L, 2, 0), luaL_optnumber(L, 3, 0));
    return 0;
}
static int l_cairo_line_to(lua_State *L) {
    RmDraw2DOps *o = cur_ops();
    if (o) o->line_to(o->ctx, luaL_optnumber(L, 2, 0), luaL_optnumber(L, 3, 0));
    return 0;
}
static int l_cairo_rectangle(lua_State *L) {
    RmDraw2DOps *o = cur_ops();
    if (o) o->rectangle(o->ctx, luaL_optnumber(L, 2, 0), luaL_optnumber(L, 3, 0),
                        luaL_optnumber(L, 4, 0), luaL_optnumber(L, 5, 0));
    return 0;
}
static int l_cairo_select_font_face(lua_State *L) {
    RmDraw2DOps *o = cur_ops();
    if (o) o->select_font_face(o->ctx, luaL_optstring(L, 2, "Inter"),
                               (int)luaL_optinteger(L, 3, RM_FONT_SLANT_NORMAL),
                               (int)luaL_optinteger(L, 4, RM_FONT_WEIGHT_NORMAL));
    return 0;
}
static int l_cairo_set_font_size(lua_State *L) {
    RmDraw2DOps *o = cur_ops();
    if (o) o->set_font_size(o->ctx, luaL_optnumber(L, 2, 12));
    return 0;
}
static int l_cairo_show_text(lua_State *L) {
    RmDraw2DOps *o = cur_ops();
    if (o) o->show_text(o->ctx, luaL_optstring(L, 2, ""));
    return 0;
}

// --- conky_parse("${cpu}", "${memperc}", "${time %H:%M}", etc.) ---
static int l_conky_parse(lua_State *L) {
    const char *in = luaL_optstring(L, 1, "");
    const RmMetrics *m = g_cur_ctx ? g_cur_ctx->active_metrics : NULL;
    char out[512];
    size_t oi = 0;
    for (const char *p = in; *p && oi + 2 < sizeof(out); ) {
        if (p[0] == '$' && p[1] == '{') {
            const char *end = strchr(p + 2, '}');
            if (!end) break;
            char tok[128];
            size_t tl = (size_t)(end - (p + 2));
            if (tl >= sizeof(tok)) tl = sizeof(tok) - 1;
            memcpy(tok, p + 2, tl);
            tok[tl] = '\0';
            p = end + 1;

            char *arg = tok;
            while (*arg && *arg != ' ' && *arg != '\t') arg++;
            if (*arg) { *arg++ = '\0'; while (*arg == ' ' || *arg == '\t') arg++; }

            char val[128] = "0";
            if (m) {
                if (strcasecmp(tok, "cpu") == 0) {
                    int ci = (strncasecmp(arg, "cpu", 3) == 0) ? atoi(arg + 3) : 0;
                    double v = (ci >= 1 && ci <= m->num_cores) ? m->cpu_cores[ci - 1] : m->cpu_total;
                    snprintf(val, sizeof(val), "%.0f", v);
                } else if (strcasecmp(tok, "memperc") == 0) {
                    double pct = (m->ram_total_bytes > 0) ? (m->ram_used_bytes * 100.0 / m->ram_total_bytes) : 0.0;
                    snprintf(val, sizeof(val), "%.0f", pct);
                } else if (strcasecmp(tok, "swapperc") == 0) {
                    double pct = (m->swap_total_bytes > 0) ? (m->swap_used_bytes * 100.0 / m->swap_total_bytes) : 0.0;
                    snprintf(val, sizeof(val), "%.0f", pct);
                } else if (strcasecmp(tok, "battery_percent") == 0) {
                    snprintf(val, sizeof(val), "%.0f", m->battery_present ? m->battery_pct : 100.0);
                } else if (strcasecmp(tok, "acpitemp") == 0 || strcasecmp(tok, "hwmon") == 0) {
                    snprintf(val, sizeof(val), "%.0f", m->cpu_temp_c);
                } else if (strcasecmp(tok, "downspeedf") == 0) {
                    snprintf(val, sizeof(val), "%.1f", m->net_in_bps / 1024.0);
                } else if (strcasecmp(tok, "upspeedf") == 0) {
                    snprintf(val, sizeof(val), "%.1f", m->net_out_bps / 1024.0);
                } else if (strcasecmp(tok, "uptime_short") == 0 || strcasecmp(tok, "uptime") == 0) {
                    long s = (long)m->uptime_sec;
                    snprintf(val, sizeof(val), "%ldh %ldm", s / 3600, (s % 3600) / 60);
                } else if (strcasecmp(tok, "time") == 0) {
                    time_t now = time(NULL);
                    struct tm tmv;
                    localtime_r(&now, &tmv);
                    strftime(val, sizeof(val), arg[0] ? arg : "%H:%M", &tmv);
                } else if (strcasecmp(tok, "nodename") == 0) {
                    snprintf(val, sizeof(val), "%s", m->host_name);
                } else if (strcasecmp(tok, "kernel") == 0) {
                    snprintf(val, sizeof(val), "%s", m->os_version);
                }
            }
            size_t vl = strlen(val);
            if (oi + vl >= sizeof(out)) vl = sizeof(out) - 1 - oi;
            memcpy(out + oi, val, vl);
            oi += vl;
        } else {
            out[oi++] = *p++;
        }
    }
    out[oi] = '\0';
    lua_pushstring(L, out);
    return 1;
}

static const struct { const char *name; lua_CFunction fn; } CA_FNS[] = {
    { "cairo_xlib_surface_create", l_cairo_xlib_surface_create },
    { "cairo_surface_destroy",     l_cairo_surface_destroy },
    { "cairo_create",              l_cairo_create },
    { "cairo_destroy",             l_cairo_destroy },
    { "cairo_save",                l_cairo_save },
    { "cairo_restore",             l_cairo_restore },
    { "cairo_new_path",            l_cairo_new_path },
    { "cairo_close_path",          l_cairo_close_path },
    { "cairo_stroke",              l_cairo_stroke },
    { "cairo_stroke_preserve",     l_cairo_stroke_preserve },
    { "cairo_fill",                l_cairo_fill },
    { "cairo_fill_preserve",       l_cairo_fill_preserve },
    { "cairo_translate",           l_cairo_translate },
    { "cairo_rotate",              l_cairo_rotate },
    { "cairo_scale",               l_cairo_scale },
    { "cairo_set_source_rgba",     l_cairo_set_source_rgba },
    { "cairo_set_source_rgb",      l_cairo_set_source_rgb },
    { "cairo_set_line_width",      l_cairo_set_line_width },
    { "cairo_set_line_cap",        l_cairo_set_line_cap },
    { "cairo_arc",                 l_cairo_arc },
    { "cairo_arc_negative",        l_cairo_arc_negative },
    { "cairo_move_to",             l_cairo_move_to },
    { "cairo_line_to",             l_cairo_line_to },
    { "cairo_rectangle",           l_cairo_rectangle },
    { "cairo_select_font_face",    l_cairo_select_font_face },
    { "cairo_set_font_size",       l_cairo_set_font_size },
    { "cairo_show_text",           l_cairo_show_text },
    { "conky_parse",               l_conky_parse },
    { NULL, NULL }
};

static int ck_run_script_file(lua_State *L, const char *path) {
    if (!path || !path[0] || strstr(path, "..") != NULL) return -1;
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 512 * 1024) { fclose(fp); return -1; }
    char *src = (char *)malloc((size_t)sz + 1);
    if (!src) { fclose(fp); return -1; }
    size_t n = fread(src, 1, (size_t)sz, fp);
    fclose(fp);
    src[n] = '\0';
    lua_sethook(L, ck_hook_limit, LUA_MASKCOUNT, 400000);
    int rc = luaL_dostring(L, src);
    if (rc != LUA_OK) {
        fprintf(stderr, "purrallax-widgets: conky lua load error (%s): %s\n", path, lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    free(src);
    return rc == LUA_OK ? 0 : -1;
}

static int l_safe_require(lua_State *L) {
    const char *mod = luaL_checkstring(L, 1);
    if (!mod || !mod[0]) return 0;
    if (strcmp(mod, "cairo") == 0 || strcmp(mod, "cairo_xlib") == 0) {
        lua_pushboolean(L, 1);
        return 1;
    }
    if (strstr(mod, "..") != NULL || mod[0] == '/' || mod[0] == '\\') {
        return luaL_error(L, "sandboxed require blocked path: %s", mod);
    }
    /* Module cache in registry["_purr_loaded"] */
    lua_getfield(L, LUA_REGISTRYINDEX, "_purr_loaded");
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, "_purr_loaded");
    }
    lua_getfield(L, -1, mod);
    if (!lua_isnil(L, -1)) return 1;
    lua_pop(L, 1);

    const char *bdir = lua_tostring(L, lua_upvalueindex(1));
    if (!bdir || !bdir[0]) { lua_pop(L, 1); return 0; }
    char rel[512];
    size_t j = 0;
    for (size_t i = 0; mod[i] && j + 5 < sizeof(rel); i++) {
        rel[j++] = (mod[i] == '.') ? '/' : mod[i];
    }
    rel[j] = '\0';
    char full[1600];
    snprintf(full, sizeof(full), "%s/%s.lua", bdir, rel);
    FILE *fp = fopen(full, "rb");
    if (!fp) {
        snprintf(full, sizeof(full), "%s/%s", bdir, mod);
        if (strlen(full) > 4 && strcmp(full + strlen(full) - 4, ".lua") == 0)
            fp = fopen(full, "rb");
    }
    if (!fp) {
        lua_pop(L, 1);
        lua_pushboolean(L, 0);
        return 1;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 512 * 1024) { fclose(fp); lua_pop(L, 1); return 0; }
    char *src = (char *)malloc((size_t)sz + 1);
    if (!src) { fclose(fp); lua_pop(L, 1); return 0; }
    size_t n = fread(src, 1, (size_t)sz, fp);
    fclose(fp);
    src[n] = '\0';

    int load_rc = luaL_loadbuffer(L, src, n, full);
    free(src);
    if (load_rc != LUA_OK) {
        return lua_error(L);
    }
    lua_sethook(L, ck_hook_limit, LUA_MASKCOUNT, 400000);
    if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
        return lua_error(L);
    }
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_pushboolean(L, 1);
    }
    lua_pushvalue(L, -1);
    lua_setfield(L, -3, mod); /* cache[mod] = result */
    lua_remove(L, -2);        /* remove cache table */
    return 1;
}

ConkyLuaCtx *conky_lua_create(const char *script_paths, const char *hook_name) {
    if (!script_paths || !script_paths[0] || !hook_name || !hook_name[0]) return NULL;

    char list[4096];
    snprintf(list, sizeof(list), "%s", script_paths);
    char base_dir[1024] = "";
    const char *sep = strchr(list, '|');
    size_t flen = sep ? (size_t)(sep - list) : strlen(list);
    if (flen < sizeof(base_dir)) {
        memcpy(base_dir, list, flen);
        base_dir[flen] = '\0';
        char *sl = strrchr(base_dir, '/');
        if (sl) *sl = '\0';
        else base_dir[0] = '\0';
    }

    lua_State *L = luaL_newstate();
    if (!L) return NULL;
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
    const char *blocked[] = { "dofile", "loadfile", "load", NULL };
    for (int i = 0; blocked[i]; i++) { lua_pushnil(L); lua_setglobal(L, blocked[i]); }
    /* Provide sandboxed require() restricted strictly to the theme's own directory. */
    lua_pushstring(L, base_dir);
    lua_pushcclosure(L, l_safe_require, 1);
    lua_setglobal(L, "require");

    for (int i = 0; CA_FNS[i].name; i++) {
        lua_pushcfunction(L, CA_FNS[i].fn);
        lua_setglobal(L, CA_FNS[i].name);
    }
    lua_pushinteger(L, CAIRO_LINE_CAP_BUTT);    lua_setglobal(L, "CAIRO_LINE_CAP_BUTT");
    lua_pushinteger(L, CAIRO_LINE_CAP_ROUND);   lua_setglobal(L, "CAIRO_LINE_CAP_ROUND");
    lua_pushinteger(L, CAIRO_LINE_CAP_SQUARE);  lua_setglobal(L, "CAIRO_LINE_CAP_SQUARE");
    lua_pushinteger(L, CAIRO_FONT_SLANT_NORMAL);lua_setglobal(L, "CAIRO_FONT_SLANT_NORMAL");
    lua_pushinteger(L, CAIRO_FONT_WEIGHT_NORMAL);lua_setglobal(L, "CAIRO_FONT_WEIGHT_NORMAL");
    lua_pushinteger(L, CAIRO_FONT_WEIGHT_BOLD); lua_setglobal(L, "CAIRO_FONT_WEIGHT_BOLD");

    int loaded = 0;
    char *sp = NULL;
    for (char *tok = strtok_r(list, "|", &sp); tok; tok = strtok_r(NULL, "|", &sp)) {
        if (ck_run_script_file(L, tok) == 0) loaded++;
    }
    if (loaded == 0) {
        lua_close(L);
        return NULL;
    }

    ConkyLuaCtx *ctx = (ConkyLuaCtx *)calloc(1, sizeof(*ctx));
    if (!ctx) { lua_close(L); return NULL; }
    ctx->L = L;
    snprintf(ctx->base_dir, sizeof(ctx->base_dir), "%s", base_dir);
    if (strncmp(hook_name, "conky_", 6) == 0)
        snprintf(ctx->hook, sizeof(ctx->hook), "%s", hook_name);
    else
        snprintf(ctx->hook, sizeof(ctx->hook), "conky_%s", hook_name);
    return ctx;
}

void conky_lua_destroy(ConkyLuaCtx *ctx) {
    if (!ctx) return;
    if (ctx->L) lua_close(ctx->L);
    free(ctx);
}

void conky_lua_draw(ConkyLuaCtx *ctx, cairo_t *cr, double w, double h, const RmMetrics *metrics) {
    if (!ctx || !ctx->L || !cr || !ctx->hook[0]) return;
    ctx->active_cr = cr;
    init_cairo_ops(&ctx->ops, cr);
    ctx->active_metrics = metrics;
    g_cur_ctx = ctx;

    // Populate conky_window table
    lua_newtable(ctx->L);
    lua_pushinteger(ctx->L, (lua_Integer)w); lua_setfield(ctx->L, -2, "width");
    lua_pushinteger(ctx->L, (lua_Integer)h); lua_setfield(ctx->L, -2, "height");
    lua_pushboolean(ctx->L, 1);              lua_setfield(ctx->L, -2, "drawable");
    lua_pushboolean(ctx->L, 1);              lua_setfield(ctx->L, -2, "visual");
    lua_setglobal(ctx->L, "conky_window");

    lua_getglobal(ctx->L, ctx->hook);
    if (!lua_isfunction(ctx->L, -1)) {
        lua_pop(ctx->L, 1);
        // Fallback: try unprefixed hook name
        if (strncmp(ctx->hook, "conky_", 6) == 0) {
            lua_getglobal(ctx->L, ctx->hook + 6);
        }
    }
    if (lua_isfunction(ctx->L, -1)) {
        lua_sethook(ctx->L, ck_hook_limit, LUA_MASKCOUNT, 400000);
        if (lua_pcall(ctx->L, 0, 0, 0) != LUA_OK) {
            fprintf(stderr, "purrallax-widgets: conky lua hook error (%s): %s\n",
                    ctx->hook, lua_tostring(ctx->L, -1));
            lua_pop(ctx->L, 1);
        }
    } else {
        lua_pop(ctx->L, 1);
    }

    g_cur_ctx = NULL;
    ctx->active_cr = NULL;
    ctx->active_metrics = NULL;
}
