// Purrallax Windows WorkerW desktop host.
// Build:
//   blood build core_abi --release --target windows-x64 --emit cdylib --emit-header include\purrallax_core.h -o purrallax_core.dll
//   cl /O2 windows\purrallax_win.c purrallax_core.lib user32.lib d3d11.lib dxgi.lib winhttp.lib

#ifdef _WIN32
#include <windows.h>
#include <stdio.h>
#include "../include/purrallax_core.h"

static BOOL CALLBACK enum_workerw_cb(HWND hwnd, LPARAM lparam) {
    HWND shell = FindWindowExW(hwnd, NULL, L"SHELLDLL_DefView", NULL);
    if (shell != NULL) {
        HWND *out = (HWND *)lparam;
        *out = FindWindowExW(NULL, hwnd, L"WorkerW", NULL);
    }
    return TRUE;
}

HWND purr_win_find_desktop_host(void) {
    HWND progman = FindWindowW(L"Progman", NULL);
    if (!progman) return NULL;
    DWORD_PTR result = 0;
    SendMessageTimeoutW(progman, 0x052C, 0, 0, SMTO_NORMAL, 1000, &result);
    HWND workerw = NULL;
    EnumWindows(enum_workerw_cb, (LPARAM)&workerw);
    return workerw;
}

int main(void) {
    blood_thread_enter();
    purrallax_core_abi_PurrEngineC st = {0};
    purr_core_engine_init(&st);
    HWND host = purr_win_find_desktop_host();
    printf("purrallax-win: host=%p worker=%d (compile D3D11 + MediaFoundation NV12 swapchain on Windows)\n", host, st.worker);
    blood_thread_leave();
    return host ? 0 : 1;
}
#endif
