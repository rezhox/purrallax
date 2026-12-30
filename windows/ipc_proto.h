#pragma once
#ifdef _WIN32
#include <windows.h>
#include <stdint.h>

#define PURR_PIPE_NAME    L"\\\\.\\pipe\\purrallax-win"
#define PURR_PREVIEW_SHM  L"Local\\PurrallaxPreview"
#define PURR_PREV_W       260
#define PURR_PREV_H       152

typedef struct PurrPreviewShm {
    volatile LONG seq;
    uint32_t w;
    uint32_t h;
    uint32_t active;
    uint8_t  bgra[PURR_PREV_W * PURR_PREV_H * 4];
} PurrPreviewShm;

#endif
