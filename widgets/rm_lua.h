// SPDX-License-Identifier: MIT
#ifndef PURR_RM_LUA_H
#define PURR_RM_LUA_H

#include "rainmeter_ini.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*RmLuaBangFn)(void *user_data, const char *bang_cmd);

typedef struct RmLuaCtx RmLuaCtx;

// Create a strictly sandboxed Lua 5.4.7 state for a Rainmeter Measure=Script.
// Blocks io, package/loadlib, debug, os.execute/remove/rename/exit, dofile/loadfile,
// and guards every call with a 200,000-instruction timeout hook.
RmLuaCtx *rm_lua_create(const char *script_path, RmSkin *skin, RmLuaBangFn bang_cb, void *user_data);
void rm_lua_destroy(RmLuaCtx *ctx);
int rm_lua_call_init(RmLuaCtx *ctx);
// Runs Update(); populates out_num / out_str and returns 1 if valid.
int rm_lua_call_update(RmLuaCtx *ctx, double *out_num, char *out_str, size_t out_str_sz);
// Runs a Lua function call expression from [!CommandMeasure Script "Func(args)"].
int rm_lua_call_func(RmLuaCtx *ctx, const char *call_expr);

#ifdef __cplusplus
}
#endif

#endif // PURR_RM_LUA_H
