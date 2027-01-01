/* SPDX-License-Identifier: MIT
 * Parity test suite for zero-malloc C11 Purrallax core (run under ASan + UBSan + LSan).
 */
#include "purrallax_core.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    /* 1. Manifest validation */
    assert(purr_core_validate_manifest("tokyo-rain", 1, "wall.webp", "depth.png", 60, 0.35) == PURR_ME_OK);
    assert(purr_core_validate_manifest("x", 0, "../secret.png", "", 60, 0.0) == PURR_ME_UNSAFE_PATH);
    assert(purr_core_validate_manifest("x", 3, "payload.js", "", 60, 0.0) == PURR_ME_UNSUPPORTED_EXEC);
    assert(purr_core_validate_manifest("no-depth", 1, "bg.png", "  ", 60, 0.4) == PURR_ME_MISSING_DEPTH_MAP);

    /* 2. Engine state machine & zero-driver sleep invariant */
    purrallax_core_abi_PurrEngineC st;
    assert(purr_core_engine_init(&st) == 0);
    purr_core_engine_step(&st, 0, 1); /* Parallax */
    assert(st.worker == 2);
    purr_core_engine_step(&st, 2, 0); /* IdleTimeout */
    assert(st.worker == 1 && !purr_core_is_gpu_active(st.worker));
    purr_core_engine_step(&st, 1, 0); /* PointerMoved */
    assert(st.worker == 2);
    purr_core_engine_step(&st, 3, 1); /* Fullscreen */
    assert(st.worker == 1 && !purr_core_is_gpu_active(st.worker));
    purr_core_engine_step(&st, 5, 1); /* Locked */
    assert(st.worker == 0);

    /* 3. Video decode tier fallback: hw -> sw -> static */
    assert(purr_core_engine_init(&st) == 0);
    purr_core_engine_step(&st, 0, 2); /* Video */
    assert(st.worker == 3 && st.decode_tier == 0);
    purr_core_engine_step(&st, 8, 0); /* HwFail */
    assert(st.worker == 3 && st.decode_tier == 1);
    purr_core_engine_step(&st, 9, 0); /* SwFail */
    assert(st.worker == 1 && st.decode_tier == 2 && !purr_core_is_gpu_active(st.worker));

    /* 4. Deterministic fuzz sweep over state machine */
    uint64_t rng = 0x9e3779b97f4a7c15ULL;
    assert(purr_core_engine_init(&st) == 0);
    for (int i = 0; i < 1000; i++) {
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        int32_t sig = (int32_t)((rng >> 32) % 10u);
        uint64_t arg = (sig == 0) ? ((rng >> 16) % 4u) : ((rng >> 16) % 2u);
        purr_core_engine_step(&st, sig, arg);
        if (purr_core_must_sleep_gpu(&st)) assert(!purr_core_is_gpu_active(st.worker));
        if (st.outputs == 0 || st.locked) assert(st.worker == 0);
        assert(st.worker == purr_core_desired_worker(&st));
    }

    /* 5. Governor bounds */
    purrallax_core_abi_PurrGovernorC gov;
    assert(purr_core_governor_init(&gov, 120u) == 0);
    for (int i = 0; i < 100; i++) {
        purr_core_governor_update(&gov, 120u, (uint32_t)(i % 100));
        assert(gov.target_fps >= 15u && gov.target_fps <= 120u);
        assert(gov.scale_pct >= 50u && gov.scale_pct <= 100u);
    }

    /* 6. Camera clamp & settle */
    purrallax_core_abi_PurrCameraC cam;
    assert(purr_core_camera_init(&cam) == 0);
    purr_core_camera_set_target(&cam, 4.5, -3.2);
    assert(cam.target_x == 1.0 && cam.target_y == -1.0);
    for (int i = 0; i < 120; i++) purr_core_camera_step(&cam, 0.016, 10.0);
    assert(cam.cur_x == 1.0 && cam.cur_y == -1.0);

    /* 7. Playlist & Appearance */
    assert(purr_core_in_time_window(1320, 360, 0));
    assert(!purr_core_in_time_window(1320, 360, 720));
    assert(purr_core_next_index(2, 3) == 0);
    assert(purr_core_prev_index(0, 3) == 2);
    assert(purr_core_crossfade_progress(500, 1000) == 0.5);
    assert(purr_core_bar_accent_mode(0, 1) == 0);
    assert(purr_core_bar_accent_mode(1, 0) == 1);
    assert(purr_core_bar_accent_mode(1, 1) == 2);

    /* 8. Widgets & Rainmeter plugin router */
    PurrWidgetCfg w = {0};
    strcpy(w.id, "sys");
    strcpy(w.skin_path, "System.ini");
    w.x = 99999; w.y = -99999; w.anchor = 3; w.monitor = 99;
    w.opacity_pct = 1; w.scale_pct = 500; w.scale_x_pct = 500; w.scale_y_pct = 20;
    w.refresh_override_ms = 5;
    assert(purr_core_validate_widget(&w) == PURR_WE_OK);
    purr_core_clamp_widget_cfg(&w);
    assert(w.x == 8192 && w.y == -4096 && w.scale_x_pct == 400 && w.scale_y_pct == 50 && w.scale_pct == 225);
    purr_core_reset_widget_aspect(&w);
    assert(w.scale_x_pct == 225 && w.scale_y_pct == 225);

    strcpy(w.skin_path, "../secret.ini");
    assert(purr_core_validate_widget(&w) == PURR_WE_UNSAFE_PATH);
    strcpy(w.skin_path, "bad.dll");
    assert(purr_core_validate_widget(&w) == PURR_WE_UNSUPPORTED_EXT);

    assert(strcmp(purr_core_translate_plugin("HWiNFO"), "linux_hwmon") == 0);
    assert(strcmp(purr_core_translate_plugin("Chameleon"), "wallpaper_color") == 0);
    assert(!purr_core_is_supported_plugin("UnknownWin32Dll"));
    assert(purr_core_is_supported_measure("RecycleManager"));
    assert(purr_core_is_supported_meter("Rotator"));
    assert(strcmp(purr_core_classify_action("[!ToggleMeterGroup \"Stats\"]"), "toggle_group") == 0);
    assert(purr_core_is_safe_open_url("https://github.com/rezhox/purrallax"));
    assert(!purr_core_is_safe_open_url("https://evil.test; rm -rf /"));
    assert(purr_core_compat_score_pct(3, 4) == 75);

    printf("C11 core tests PASSED (zero malloc, ASan+UBSan clean)\n");
    return 0;
}
