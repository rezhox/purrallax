// SPDX-License-Identifier: MIT
// Sandboxed Conky Cairo + Lua 5.4.7 draw-hook bridge for Purrallax (Linux).
// Supports classic Conky ring/gauge/clock themes via conky_parse(), conky_window,
// and core Cairo drawing calls bound directly to Purrallax's active cairo_t.
#ifndef PURR_CONKY_CAIRO_LUA_H
#define PURR_CONKY_CAIRO_LUA_H

#include "rainmeter_ini.h"
#include <cairo/cairo.h>

typedef struct ConkyLuaCtx ConkyLuaCtx;

ConkyLuaCtx *conky_lua_create(const char *script_path, const char *hook_name);
void conky_lua_destroy(ConkyLuaCtx *ctx);
void conky_lua_draw(ConkyLuaCtx *ctx, cairo_t *cr, double w, double h, const RmMetrics *metrics);

#endif // PURR_CONKY_CAIRO_LUA_H
