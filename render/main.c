/* SPDX-License-Identifier: MIT */
#include "../core/c/purrallax_core.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int32_t purr_gpu_init(const char *mode, const char *media_path, const char *depth_path, int32_t w, int32_t h);
extern int32_t purr_gpu_draw_parallax(double ptr_x, double ptr_y, double strength, int32_t fit_mode);
extern int32_t purr_gpu_draw_video(void);
extern int32_t purr_gpu_poll_cmd(uint8_t *buf, uint64_t cap, int32_t timeout_ms);
extern int32_t purr_gpu_surface_kind(void);
extern int32_t purr_gpu_decode_tier(void);
extern uint64_t purr_gpu_frames(void);
extern void purr_gpu_shutdown(void);

static const char *surface_label(int32_t code) {
    if (code == 1) return "wlr_layer_shell";
    if (code == 2) return "xdg_toplevel";
    return "pbuffer";
}

static const char *tier_label(int32_t code) {
    if (code == 0) return "hw_dmabuf";
    if (code == 1) return "sw_yuv";
    return "parallax";
}

static unsigned long parse_u64_or(const char *s, unsigned long fb) {
    if (!s || !*s) return fb;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    return (end && end > s) ? v : fb;
}

int main(int argc, char **argv) {
    const char *mode = (argc > 1) ? argv[1] : "parallax";
    const char *media_path = (argc > 2) ? argv[2] : "";
    const char *depth_path = (argc > 3) ? argv[3] : "";
    unsigned long max_fps = (argc > 4) ? parse_u64_or(argv[4], 60UL) : 60UL;
    unsigned long depth_pct = (argc > 5) ? parse_u64_or(argv[5], 45UL) : 45UL;
    unsigned long speed_pct = (argc > 6) ? parse_u64_or(argv[6], 30UL) : 30UL;
    int32_t fit_mode = (argc > 7) ? (int32_t)parse_u64_or(argv[7], 0UL) : 0;

    int is_video = (strncmp(mode, "video", 5) == 0);
    double strength = (double)depth_pct * 0.001;
    double responsiveness = 2.0 + (double)speed_pct * 0.2;
    int32_t frame_ms = (max_fps == 0UL) ? 16 : (int32_t)(1000UL / max_fps);

    int32_t ver = purr_gpu_init(mode, media_path, depth_path, 1280, 720);
    if (ver < 0) {
        fprintf(stdout, "purrallax-render: init failed rc=%d\n", ver);
        fflush(stdout);
        return 1;
    }

    fprintf(stdout, "ready egl=%d surface=%s tier=%s fps=%lu fit=%d\n",
            ver, surface_label(purr_gpu_surface_kind()),
            tier_label(purr_gpu_decode_tier()), max_fps, fit_mode);
    fflush(stdout);

    purrallax_core_abi_PurrCameraC cam;
    purr_core_camera_init(&cam);

    int32_t first_rc = is_video
        ? purr_gpu_draw_video()
        : purr_gpu_draw_parallax(cam.cur_x, cam.cur_y, strength, fit_mode);
    if (first_rc != 0) {
        fprintf(stdout, "purrallax-render: first frame failed rc=%d\n", first_rc);
        fflush(stdout);
        purr_gpu_shutdown();
        return 2;
    }

    uint8_t buf[512];
    int running = 1;
    while (running) {
        int settled = (cam.target_x == cam.cur_x && cam.target_y == cam.cur_y);
        int32_t wait_ms = is_video ? frame_ms : (settled ? -1 : frame_ms);
        int32_t n = purr_gpu_poll_cmd(buf, sizeof(buf) - 1, wait_ms);
        int need_redraw = 0;

        if (n == -2) {
            running = 0;
        } else if (n > 0) {
            buf[n] = '\0';
            char *save = NULL;
            for (char *line = strtok_r((char *)buf, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
                while (*line == ' ' || *line == '\t') line++;
                if (strcmp(line, "quit") == 0) {
                    running = 0;
                } else if (strncmp(line, "ptr ", 4) == 0) {
                    double px = cam.target_x, py = cam.target_y;
                    if (sscanf(line + 4, "%lf %lf", &px, &py) == 2)
                        purr_core_camera_set_target(&cam, px, py);
                } else if (strncmp(line, "depth ", 6) == 0) {
                    strength = (double)parse_u64_or(line + 6, 45UL) * 0.001;
                    need_redraw = 1;
                } else if (strncmp(line, "speed ", 6) == 0) {
                    responsiveness = 2.0 + (double)parse_u64_or(line + 6, 30UL) * 0.2;
                } else if (strncmp(line, "fps ", 4) == 0) {
                    unsigned long f = parse_u64_or(line + 4, 60UL);
                    if (f < 15UL) f = 15UL;
                    if (f > 240UL) f = 240UL;
                    frame_ms = (int32_t)(1000UL / f);
                } else if (strncmp(line, "fit ", 4) == 0) {
                    fit_mode = (int32_t)parse_u64_or(line + 4, 0UL);
                    need_redraw = 1;
                }
            }
        }

        if (running) {
            if (is_video) {
                if (purr_gpu_draw_video() != 0) running = 0;
            } else if (!(cam.target_x == cam.cur_x && cam.target_y == cam.cur_y)) {
                purr_core_camera_step(&cam, 0.016, responsiveness);
                (void)purr_gpu_draw_parallax(cam.cur_x, cam.cur_y, strength, fit_mode);
            } else if (need_redraw) {
                (void)purr_gpu_draw_parallax(cam.cur_x, cam.cur_y, strength, fit_mode);
            }
        }
    }

    purr_gpu_shutdown();
    return 0;
}
