/* SPDX-License-Identifier: MIT */
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

extern int32_t purr_dmabuf_init(const char *video_path);
extern int32_t purr_dmabuf_present_next(void);
extern int32_t purr_dmabuf_wait(int32_t timeout_ms);
extern int32_t purr_dmabuf_live_fps(void);
extern uint64_t purr_dmabuf_frames(void);
extern void purr_dmabuf_shutdown(void);

int main(int argc, char **argv) {
    if (argc < 2) {
        fputs("usage: purrallax-video <path.mp4> [max_fps]\n", stdout);
        return 1;
    }
    const char *path = argv[1];
    unsigned long max_fps = (argc > 2) ? strtoul(argv[2], NULL, 10) : 0UL;
    int32_t frame_ms = (max_fps == 0UL) ? 0 : (int32_t)(1000UL / max_fps);

    int32_t sk = purr_dmabuf_init(path);
    if (sk < 0) {
        fprintf(stdout, "purrallax-video: zero-egl init failed rc=%d\n", sk);
        fflush(stdout);
        return 1;
    }

    const char *slabel = (sk == 1) ? "wlr_layer_shell"
                       : (sk == 3) ? "kde_plasma_feed"
                                   : "xdg_toplevel";
    fprintf(stdout, "ready zero_egl=1 surface=%s format=NV12\n", slabel);
    fflush(stdout);

    int rc = 0;
    for (;;) {
        int32_t pr = purr_dmabuf_present_next();
        if (pr < 0) {
            fprintf(stdout, "purrallax-video: present failed rc=%d\n", pr);
            fflush(stdout);
            rc = 2;
            break;
        }
        if (purr_dmabuf_wait(frame_ms) == -2) break;
        int32_t lf = purr_dmabuf_live_fps();
        if (lf >= 15 && lf <= 240) frame_ms = 1000 / lf;
    }
    uint64_t total = purr_dmabuf_frames();
    purr_dmabuf_shutdown();
    if (rc == 0) {
        fprintf(stdout, "done frames=%" PRIu64 "\n", total);
        fflush(stdout);
    }
    return rc;
}
