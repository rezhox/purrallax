#pragma once
#ifdef _WIN32
#include <windows.h>
#include <stdint.h>

#define PURR_STUDIO_PREV_W 260
#define PURR_STUDIO_PREV_H 152
#define WM_PURR_PREVIEW_FRAME (WM_APP + 55)

void studio_preview_init(HWND notify_hwnd);
void studio_preview_shutdown(void);
void studio_preview_set_target(const wchar_t *video_path_or_null);
/* Copies latest decoded BGRA frame if gen matches current target. Returns true if copied. */
bool studio_preview_take_frame(LONG expected_gen, uint8_t *dst_bgra, int w, int h);
LONG studio_preview_gen(void);
#endif
