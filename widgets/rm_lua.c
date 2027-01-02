// SPDX-License-Identifier: MIT
// Sandboxed Lua 5.4.7 host implementing Rainmeter's SKIN: API for Measure=Script.

#define _GNU_SOURCE
#include "rm_lua.h"

#include "lua/lua.h"
#include "lua/lauxlib.h"
#include "lua/lualib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define strcasecmp _stricmp
#else
#include <strings.h>
#endif

struct RmLuaCtx {
    lua_State *L;
    RmSkin *skin;
    RmLuaBangFn bang_cb;
    void *user_data;
    int initialized;
};

static RmLuaCtx *get_ctx(lua_State *L) {
    lua_getfield(L, LUA_REGISTRYINDEX, "purr_ctx");
    RmLuaCtx *ctx = (RmLuaCtx *)lua_touserdata(L, -1);
    lua_pop(L, 1);
    return ctx;
}

static void limit_hook(lua_State *L, lua_Debug *ar) {
    (void)ar;
    luaL_error(L, "script exceeded instruction limit");
}

// ---------- Measure proxy ----------
static int l_ms_get_value(lua_State *L) {
    RmLuaCtx *ctx = get_ctx(L);
    lua_getfield(L, 1, "_name");
    const char *name = lua_tostring(L, -1);
    lua_pop(L, 1);
    const RmMeasure *m = (ctx && ctx->skin && name) ? rm_find_measure(ctx->skin, name) : NULL;
    lua_pushnumber(L, m ? m->num_val : 0.0);
    return 1;
}

static int l_ms_get_string(lua_State *L) {
    RmLuaCtx *ctx = get_ctx(L);
    lua_getfield(L, 1, "_name");
    const char *name = lua_tostring(L, -1);
    lua_pop(L, 1);
    const RmMeasure *m = (ctx && ctx->skin && name) ? rm_find_measure(ctx->skin, name) : NULL;
    lua_pushstring(L, (m && m->text_val[0]) ? m->text_val : "");
    return 1;
}

static int l_ms_get_name(lua_State *L) {
    lua_getfield(L, 1, "_name");
    return 1;
}

static int l_ms_get_min(lua_State *L) {
    RmLuaCtx *ctx = get_ctx(L);
    lua_getfield(L, 1, "_name");
    const char *name = lua_tostring(L, -1);
    lua_pop(L, 1);
    const RmMeasure *m = (ctx && ctx->skin && name) ? rm_find_measure(ctx->skin, name) : NULL;
    lua_pushnumber(L, m ? m->min_val : 0.0);
    return 1;
}

static int l_ms_get_max(lua_State *L) {
    RmLuaCtx *ctx = get_ctx(L);
    lua_getfield(L, 1, "_name");
    const char *name = lua_tostring(L, -1);
    lua_pop(L, 1);
    const RmMeasure *m = (ctx && ctx->skin && name) ? rm_find_measure(ctx->skin, name) : NULL;
    lua_pushnumber(L, m ? m->max_val : 100.0);
    return 1;
}

static int l_ms_get_rel(lua_State *L) {
    RmLuaCtx *ctx = get_ctx(L);
    lua_getfield(L, 1, "_name");
    const char *name = lua_tostring(L, -1);
    lua_pop(L, 1);
    const RmMeasure *m = (ctx && ctx->skin && name) ? rm_find_measure(ctx->skin, name) : NULL;
    double rel = 0.0;
    if (m && m->max_val > m->min_val) {
        rel = (m->num_val - m->min_val) / (m->max_val - m->min_val);
        if (rel < 0.0) rel = 0.0;
        if (rel > 1.0) rel = 1.0;
    }
    lua_pushnumber(L, rel);
    return 1;
}

// ---------- Meter proxy ----------
static int l_mt_get_name(lua_State *L) {
    lua_getfield(L, 1, "_name");
    return 1;
}

static int l_mt_get_xywh(lua_State *L, int which) {
    RmLuaCtx *ctx = get_ctx(L);
    lua_getfield(L, 1, "_name");
    const char *name = lua_tostring(L, -1);
    lua_pop(L, 1);
    RmMeter *mt = (ctx && ctx->skin && name) ? rm_find_meter_mut(ctx->skin, name) : NULL;
    double v = 0.0;
    if (mt) {
        if (which == 0) v = mt->last_x;
        else if (which == 1) v = mt->last_y;
        else if (which == 2) v = mt->last_w;
        else v = mt->last_h;
    }
    lua_pushnumber(L, v);
    return 1;
}
static int l_mt_get_x(lua_State *L) { return l_mt_get_xywh(L, 0); }
static int l_mt_get_y(lua_State *L) { return l_mt_get_xywh(L, 1); }
static int l_mt_get_w(lua_State *L) { return l_mt_get_xywh(L, 2); }
static int l_mt_get_h(lua_State *L) { return l_mt_get_xywh(L, 3); }

static int l_mt_show(lua_State *L) {
    RmLuaCtx *ctx = get_ctx(L);
    lua_getfield(L, 1, "_name");
    const char *name = lua_tostring(L, -1);
    lua_pop(L, 1);
    RmMeter *mt = (ctx && ctx->skin && name) ? rm_find_meter_mut(ctx->skin, name) : NULL;
    if (mt) mt->hidden = 0;
    return 0;
}

static int l_mt_hide(lua_State *L) {
    RmLuaCtx *ctx = get_ctx(L);
    lua_getfield(L, 1, "_name");
    const char *name = lua_tostring(L, -1);
    lua_pop(L, 1);
    RmMeter *mt = (ctx && ctx->skin && name) ? rm_find_meter_mut(ctx->skin, name) : NULL;
    if (mt) mt->hidden = 1;
    return 0;
}

static int l_mt_set_text(lua_State *L) {
    RmLuaCtx *ctx = get_ctx(L);
    lua_getfield(L, 1, "_name");
    const char *name = lua_tostring(L, -1);
    const char *txt = luaL_optstring(L, 2, "");
    lua_pop(L, 1);
    RmMeter *mt = (ctx && ctx->skin && name) ? rm_find_meter_mut(ctx->skin, name) : NULL;
    if (mt && txt) {
        strncpy(mt->text, txt, sizeof(mt->text) - 1);
        mt->text[sizeof(mt->text) - 1] = '\0';
    }
    return 0;
}

// ---------- SKIN: table ----------
static int l_skin_get_measure(lua_State *L) {
    const char *name = luaL_checkstring(L, 2);
    RmLuaCtx *ctx = get_ctx(L);
    if (!ctx || !ctx->skin || !rm_find_measure(ctx->skin, name)) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushstring(L, name);
    lua_setfield(L, -2, "_name");
    lua_pushcfunction(L, l_ms_get_value); lua_setfield(L, -2, "GetValue");
    lua_pushcfunction(L, l_ms_get_string); lua_setfield(L, -2, "GetStringValue");
    lua_pushcfunction(L, l_ms_get_name); lua_setfield(L, -2, "GetName");
    lua_pushcfunction(L, l_ms_get_min); lua_setfield(L, -2, "GetMinValue");
    lua_pushcfunction(L, l_ms_get_max); lua_setfield(L, -2, "GetMaxValue");
    lua_pushcfunction(L, l_ms_get_rel); lua_setfield(L, -2, "GetRelativeValue");
    return 1;
}

static int l_skin_get_meter(lua_State *L) {
    const char *name = luaL_checkstring(L, 2);
    RmLuaCtx *ctx = get_ctx(L);
    if (!ctx || !ctx->skin || !rm_find_meter_mut(ctx->skin, name)) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushstring(L, name);
    lua_setfield(L, -2, "_name");
    lua_pushcfunction(L, l_mt_get_name); lua_setfield(L, -2, "GetName");
    lua_pushcfunction(L, l_mt_get_x); lua_setfield(L, -2, "GetX");
    lua_pushcfunction(L, l_mt_get_y); lua_setfield(L, -2, "GetY");
    lua_pushcfunction(L, l_mt_get_w); lua_setfield(L, -2, "GetW");
    lua_pushcfunction(L, l_mt_get_h); lua_setfield(L, -2, "GetH");
    lua_pushcfunction(L, l_mt_show); lua_setfield(L, -2, "Show");
    lua_pushcfunction(L, l_mt_hide); lua_setfield(L, -2, "Hide");
    lua_pushcfunction(L, l_mt_set_text); lua_setfield(L, -2, "SetText");
    return 1;
}

static int l_skin_get_var(lua_State *L) {
    const char *name = luaL_checkstring(L, 2);
    const char *def = luaL_optstring(L, 3, "");
    RmLuaCtx *ctx = get_ctx(L);
    if (ctx && ctx->skin) {
        for (int i = 0; i < ctx->skin->num_vars; i++) {
            if (strcasecmp(ctx->skin->vars[i].key, name) == 0) {
                lua_pushstring(L, ctx->skin->vars[i].val);
                return 1;
            }
        }
    }
    lua_pushstring(L, def);
    return 1;
}

static int l_skin_replace_vars(lua_State *L) {
    const char *s = luaL_checkstring(L, 2);
    RmLuaCtx *ctx = get_ctx(L);
    char out[RM_MAX_LONG];
    if (ctx && ctx->skin) rm_expand_measures(ctx->skin, s, out, sizeof(out));
    else { strncpy(out, s, sizeof(out) - 1); out[sizeof(out) - 1] = '\0'; }
    rm_decode_escapes(out, sizeof(out));
    lua_pushstring(L, out);
    return 1;
}

static int l_skin_parse_formula(lua_State *L) {
    const char *expr = luaL_checkstring(L, 2);
    RmLuaCtx *ctx = get_ctx(L);
    double v = rm_eval_expr(expr, ctx ? ctx->skin : NULL);
    lua_pushnumber(L, v);
    return 1;
}

static int l_skin_bang(lua_State *L) {
    RmLuaCtx *ctx = get_ctx(L);
    int top = lua_gettop(L);
    if (!ctx || !ctx->bang_cb || top < 2) return 0;
    char cmd[RM_MAX_LONG] = "[";
    size_t pos = 1;
    for (int i = 2; i <= top && pos + 3 < sizeof(cmd); i++) {
        const char *part = lua_tostring(L, i);
        if (!part) continue;
        if (i > 2 && pos + 1 < sizeof(cmd)) cmd[pos++] = ' ';
        int need_q = (i > 2 && strpbrk(part, " \t") != NULL && part[0] != '"');
        if (need_q && pos + 1 < sizeof(cmd)) cmd[pos++] = '"';
        size_t n = strlen(part);
        if (n >= sizeof(cmd) - pos - 3) n = sizeof(cmd) - pos - 3;
        memcpy(cmd + pos, part, n);
        pos += n;
        if (need_q && pos + 1 < sizeof(cmd)) cmd[pos++] = '"';
    }
    if (pos + 1 < sizeof(cmd)) cmd[pos++] = ']';
    cmd[pos] = '\0';
    ctx->bang_cb(ctx->user_data, cmd);
    return 0;
}

static int l_skin_make_abs(lua_State *L) {
    const char *rel = luaL_checkstring(L, 2);
    RmLuaCtx *ctx = get_ctx(L);
    char out[RM_MAX_LONG];
    rm_resolve_path(ctx && ctx->skin ? ctx->skin->skin_dir : ".", rel, out, sizeof(out));
    lua_pushstring(L, out);
    return 1;
}

static void open_safe_libs(lua_State *L) {
    static const luaL_Reg safe_libs[] = {
        { LUA_GNAME, luaopen_base },
        { LUA_TABLIBNAME, luaopen_table },
        { LUA_STRLIBNAME, luaopen_string },
        { LUA_MATHLIBNAME, luaopen_math },
        { LUA_UTF8LIBNAME, luaopen_utf8 },
        { LUA_OSLIBNAME, luaopen_os },
        { NULL, NULL }
    };
    for (const luaL_Reg *lib = safe_libs; lib->func; lib++) {
        luaL_requiref(L, lib->name, lib->func, 1);
        lua_pop(L, 1);
    }
    // Strip dangerous globals & OS calls strictly (sandbox)
    const char *bad_globals[] = { "dofile", "loadfile", "io", "package", "debug", "require", NULL };
    for (int i = 0; bad_globals[i]; i++) {
        lua_pushnil(L);
        lua_setglobal(L, bad_globals[i]);
    }
    lua_getglobal(L, "os");
    if (lua_istable(L, -1)) {
        const char *bad_os[] = { "execute", "remove", "rename", "exit", "tmpname", "setenv", NULL };
        for (int i = 0; bad_os[i]; i++) {
            lua_pushnil(L);
            lua_setfield(L, -2, bad_os[i]);
        }
    }
    lua_pop(L, 1);
}

RmLuaCtx *rm_lua_create(const char *script_path, RmSkin *skin, RmLuaBangFn bang_cb, void *user_data) {
    if (!script_path || !script_path[0] || !skin) return NULL;
    if (strstr(script_path, "..") != NULL) return NULL;

    lua_State *L = luaL_newstate();
    if (!L) return NULL;
    open_safe_libs(L);

    RmLuaCtx *ctx = (RmLuaCtx *)calloc(1, sizeof(RmLuaCtx));
    if (!ctx) { lua_close(L); return NULL; }
    ctx->L = L;
    ctx->skin = skin;
    ctx->bang_cb = bang_cb;
    ctx->user_data = user_data;

    lua_pushlightuserdata(L, ctx);
    lua_setfield(L, LUA_REGISTRYINDEX, "purr_ctx");

    // Register SKIN global
    lua_newtable(L);
    lua_pushcfunction(L, l_skin_get_measure); lua_setfield(L, -2, "GetMeasure");
    lua_pushcfunction(L, l_skin_get_meter); lua_setfield(L, -2, "GetMeter");
    lua_pushcfunction(L, l_skin_get_var); lua_setfield(L, -2, "GetVariable");
    lua_pushcfunction(L, l_skin_replace_vars); lua_setfield(L, -2, "ReplaceVariables");
    lua_pushcfunction(L, l_skin_parse_formula); lua_setfield(L, -2, "ParseFormula");
    lua_pushcfunction(L, l_skin_bang); lua_setfield(L, -2, "Bang");
    lua_pushcfunction(L, l_skin_make_abs); lua_setfield(L, -2, "MakePathAbsolute");
    lua_setglobal(L, "SKIN");

    lua_sethook(L, limit_hook, LUA_MASKCOUNT, 200000);
    if (luaL_dofile(L, script_path) != LUA_OK) {
        fprintf(stderr, "purrallax-widgets: lua load error (%s): %s\n",
                script_path, lua_tostring(L, -1));
        lua_pop(L, 1);
        rm_lua_destroy(ctx);
        return NULL;
    }
    return ctx;
}

void rm_lua_destroy(RmLuaCtx *ctx) {
    if (!ctx) return;
    if (ctx->L) lua_close(ctx->L);
    free(ctx);
}

int rm_lua_call_init(RmLuaCtx *ctx) {
    if (!ctx || !ctx->L || ctx->initialized) return 0;
    ctx->initialized = 1;
    lua_getglobal(ctx->L, "Initialize");
    if (!lua_isfunction(ctx->L, -1)) { lua_pop(ctx->L, 1); return 0; }
    lua_sethook(ctx->L, limit_hook, LUA_MASKCOUNT, 200000);
    if (lua_pcall(ctx->L, 0, 0, 0) != LUA_OK) {
        fprintf(stderr, "purrallax-widgets: lua Initialize error: %s\n", lua_tostring(ctx->L, -1));
        lua_pop(ctx->L, 1);
        return -1;
    }
    return 1;
}

int rm_lua_call_update(RmLuaCtx *ctx, double *out_num, char *out_str, size_t out_str_sz) {
    if (!ctx || !ctx->L) return 0;
    if (!ctx->initialized) rm_lua_call_init(ctx);
    lua_getglobal(ctx->L, "Update");
    if (!lua_isfunction(ctx->L, -1)) { lua_pop(ctx->L, 1); return 0; }
    lua_sethook(ctx->L, limit_hook, LUA_MASKCOUNT, 200000);
    if (lua_pcall(ctx->L, 0, 1, 0) != LUA_OK) {
        fprintf(stderr, "purrallax-widgets: lua Update error: %s\n", lua_tostring(ctx->L, -1));
        lua_pop(ctx->L, 1);
        return 0;
    }
    int valid = 0;
    if (lua_isnumber(ctx->L, -1)) {
        double v = lua_tonumber(ctx->L, -1);
        if (out_num) *out_num = v;
        if (out_str && out_str_sz > 0) snprintf(out_str, out_str_sz, "%.4g", v);
        valid = 1;
    } else if (lua_isstring(ctx->L, -1)) {
        const char *s = lua_tostring(ctx->L, -1);
        if (s) {
            if (out_str && out_str_sz > 0) {
                strncpy(out_str, s, out_str_sz - 1);
                out_str[out_str_sz - 1] = '\0';
            }
            if (out_num) *out_num = strtod(s, NULL);
            valid = 1;
        }
    }
    lua_pop(ctx->L, 1);
    return valid;
}

int rm_lua_call_func(RmLuaCtx *ctx, const char *call_expr) {
    if (!ctx || !ctx->L || !call_expr || !call_expr[0]) return 0;
    if (!ctx->initialized) rm_lua_call_init(ctx);
    lua_sethook(ctx->L, limit_hook, LUA_MASKCOUNT, 200000);
    if (luaL_dostring(ctx->L, call_expr) != LUA_OK) {
        fprintf(stderr, "purrallax-widgets: lua CommandMeasure error (%s): %s\n",
                call_expr, lua_tostring(ctx->L, -1));
        lua_pop(ctx->L, 1);
        return -1;
    }
    return 1;
}
