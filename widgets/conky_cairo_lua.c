// SPDX-License-Identifier: MIT
// Sandboxed Conky Cairo + Lua 5.4.7 draw-hook bridge for Purrallax (Linux).
#define _GNU_SOURCE
#include "conky_cairo_lua.h"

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
    cairo_t *active_cr;
    const RmMetrics *active_metrics;
};

static ConkyLuaCtx *g_cur_ctx = NULL;

static void ck_hook_limit(lua_State *L, lua_Debug *ar) {
    (void)ar;
    luaL_error(L, "conky lua draw hook exceeded instruction limit");
}

static cairo_t *cur_cr(void) {
    return g_cur_ctx ? g_cur_ctx->active_cr : NULL;
}

// --- Conky surface/context shims mapped straight onto Purrallax's active cairo_t ---
static int l_cairo_xlib_surface_create(lua_State *L) { lua_pushlightuserdata(L, (void *)1); return 1; }
static int l_cairo_surface_destroy(lua_State *L) { (void)L; return 0; }
static int l_cairo_create(lua_State *L) { lua_pushlightuserdata(L, cur_cr()); return 1; }
static int l_cairo_destroy(lua_State *L) { (void)L; return 0; }

// --- Core Cairo drawing bindings ---
static int l_cairo_save(lua_State *L) { (void)L; if (cur_cr()) cairo_save(cur_cr()); return 0; }
static int l_cairo_restore(lua_State *L) { (void)L; if (cur_cr()) cairo_restore(cur_cr()); return 0; }
static int l_cairo_new_path(lua_State *L) { (void)L; if (cur_cr()) cairo_new_path(cur_cr()); return 0; }
static int l_cairo_close_path(lua_State *L) { (void)L; if (cur_cr()) cairo_close_path(cur_cr()); return 0; }
static int l_cairo_stroke(lua_State *L) { (void)L; if (cur_cr()) cairo_stroke(cur_cr()); return 0; }
static int l_cairo_stroke_preserve(lua_State *L) { (void)L; if (cur_cr()) cairo_stroke_preserve(cur_cr()); return 0; }
static int l_cairo_fill(lua_State *L) { (void)L; if (cur_cr()) cairo_fill(cur_cr()); return 0; }
static int l_cairo_fill_preserve(lua_State *L) { (void)L; if (cur_cr()) cairo_fill_preserve(cur_cr()); return 0; }

static int l_cairo_translate(lua_State *L) {
    if (cur_cr()) cairo_translate(cur_cr(), luaL_optnumber(L, 2, 0), luaL_optnumber(L, 3, 0));
    return 0;
}
static int l_cairo_rotate(lua_State *L) {
    if (cur_cr()) cairo_rotate(cur_cr(), luaL_optnumber(L, 2, 0));
    return 0;
}
static int l_cairo_scale(lua_State *L) {
    if (cur_cr()) cairo_scale(cur_cr(), luaL_optnumber(L, 2, 1), luaL_optnumber(L, 3, 1));
    return 0;
}
static int l_cairo_set_source_rgba(lua_State *L) {
    if (cur_cr()) cairo_set_source_rgba(cur_cr(), luaL_optnumber(L, 2, 1), luaL_optnumber(L, 3, 1),
                                        luaL_optnumber(L, 4, 1), luaL_optnumber(L, 5, 1));
    return 0;
}
static int l_cairo_set_source_rgb(lua_State *L) {
    if (cur_cr()) cairo_set_source_rgb(cur_cr(), luaL_optnumber(L, 2, 1), luaL_optnumber(L, 3, 1),
                                       luaL_optnumber(L, 4, 1));
    return 0;
}
static int l_cairo_set_line_width(lua_State *L) {
    if (cur_cr()) cairo_set_line_width(cur_cr(), luaL_optnumber(L, 2, 1));
    return 0;
}
static int l_cairo_set_line_cap(lua_State *L) {
    if (cur_cr()) cairo_set_line_cap(cur_cr(), (cairo_line_cap_t)luaL_optinteger(L, 2, CAIRO_LINE_CAP_BUTT));
    return 0;
}
static int l_cairo_arc(lua_State *L) {
    if (cur_cr()) cairo_arc(cur_cr(), luaL_optnumber(L, 2, 0), luaL_optnumber(L, 3, 0),
                            luaL_optnumber(L, 4, 0), luaL_optnumber(L, 5, 0), luaL_optnumber(L, 6, 0));
    return 0;
}
static int l_cairo_arc_negative(lua_State *L) {
    if (cur_cr()) cairo_arc_negative(cur_cr(), luaL_optnumber(L, 2, 0), luaL_optnumber(L, 3, 0),
                                     luaL_optnumber(L, 4, 0), luaL_optnumber(L, 5, 0), luaL_optnumber(L, 6, 0));
    return 0;
}
static int l_cairo_move_to(lua_State *L) {
    if (cur_cr()) cairo_move_to(cur_cr(), luaL_optnumber(L, 2, 0), luaL_optnumber(L, 3, 0));
    return 0;
}
static int l_cairo_line_to(lua_State *L) {
    if (cur_cr()) cairo_line_to(cur_cr(), luaL_optnumber(L, 2, 0), luaL_optnumber(L, 3, 0));
    return 0;
}
static int l_cairo_rectangle(lua_State *L) {
    if (cur_cr()) cairo_rectangle(cur_cr(), luaL_optnumber(L, 2, 0), luaL_optnumber(L, 3, 0),
                                  luaL_optnumber(L, 4, 0), luaL_optnumber(L, 5, 0));
    return 0;
}
static int l_cairo_select_font_face(lua_State *L) {
    if (cur_cr()) cairo_select_font_face(cur_cr(), luaL_optstring(L, 2, "Inter"),
                                         (cairo_font_slant_t)luaL_optinteger(L, 3, CAIRO_FONT_SLANT_NORMAL),
                                         (cairo_font_weight_t)luaL_optinteger(L, 4, CAIRO_FONT_WEIGHT_NORMAL));
    return 0;
}
static int l_cairo_set_font_size(lua_State *L) {
    if (cur_cr()) cairo_set_font_size(cur_cr(), luaL_optnumber(L, 2, 12));
    return 0;
}
static int l_cairo_show_text(lua_State *L) {
    if (cur_cr()) {
        cairo_show_text(cur_cr(), luaL_optstring(L, 2, ""));
        cairo_new_path(cur_cr());
    }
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

ConkyLuaCtx *conky_lua_create(const char *script_path, const char *hook_name) {
    if (!script_path || !script_path[0] || !hook_name || !hook_name[0]) return NULL;
    if (strstr(script_path, "..") != NULL) return NULL;
    FILE *fp = fopen(script_path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 512 * 1024) { fclose(fp); return NULL; }
    char *src = (char *)malloc((size_t)sz + 1);
    if (!src) { fclose(fp); return NULL; }
    size_t n = fread(src, 1, (size_t)sz, fp);
    fclose(fp);
    src[n] = '\0';

    lua_State *L = luaL_newstate();
    if (!L) { free(src); return NULL; }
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

    lua_sethook(L, ck_hook_limit, LUA_MASKCOUNT, 400000);
    if (luaL_dostring(L, src) != LUA_OK) {
        fprintf(stderr, "purrallax-widgets: conky lua load error: %s\n", lua_tostring(L, -1));
        lua_close(L);
        free(src);
        return NULL;
    }
    free(src);

    ConkyLuaCtx *ctx = (ConkyLuaCtx *)calloc(1, sizeof(*ctx));
    if (!ctx) { lua_close(L); return NULL; }
    ctx->L = L;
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
