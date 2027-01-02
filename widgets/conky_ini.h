// SPDX-License-Identifier: MIT
// Native sandboxed Conky widget parser -> Purrallax RmSkin/RmMeter translator.
// Supports both modern Lua configs (conky.config + conky.text) and legacy
// pre-1.10 .conkyrc (TEXT separator). Zero external dependencies (uses vendored
// Lua 5.4.7). Never executes ${exec*} shell commands or arbitrary Lua OS/IO calls.
#ifndef PURR_CONKY_INI_H
#define PURR_CONKY_INI_H

#include "rainmeter_ini.h"

#ifdef __cplusplus
extern "C" {
#endif

// Returns 1 if path looks like a Conky widget config (.conkyrc, .conky, or a
// .conf containing conky.config / conky.text / TEXT).
int conky_is_conky_file(const char *path);

// Loads a Conky config file into an RmSkin ready for Purrallax's native renderer.
// Returns 0 on success, -1 on error.
int conky_load_skin(const char *path, int screen_w, int screen_h, RmSkin *out);

#ifdef __cplusplus
}
#endif

#endif // PURR_CONKY_INI_H
