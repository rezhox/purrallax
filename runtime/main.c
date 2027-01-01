/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include "../core/c/purrallax_core.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int32_t purr_ipc_listen(void);
extern int32_t purr_ipc_wait_cmd(uint8_t *buf, uint64_t cap, int32_t timeout_ms);
extern int32_t purr_ipc_reply(const uint8_t *buf, uint64_t len);
extern int32_t purr_ipc_spawn_worker(
    const char *bin_path, const char *mode, const char *media_path, const char *depth_path,
    uint32_t max_fps, uint32_t depth_pct, uint32_t speed_pct, uint32_t fit_mode);
extern int32_t purr_ipc_send_worker(const uint8_t *buf, uint64_t len);
extern void purr_ipc_stop_worker(void);
extern int32_t purr_ipc_worker_pid(void);
extern void purr_ipc_close(void);
extern int32_t purr_ipc_shm_commit_best(const char *fallback_ppm);
extern void purr_ipc_clear_resume(void);
extern void purr_shm_clear(void);
extern int32_t purr_ipc_write_config(const char *name, const uint8_t *buf, uint64_t len);
extern int32_t purr_ipc_read_config(const char *name, uint8_t *buf, uint64_t cap);

typedef struct RuntimeCfg {
    uint32_t depth_pct;
    uint32_t speed_pct;
    uint32_t max_fps;
    uint32_t fit_mode;
    int policy_fullscreen;
    int policy_occluded;
    int policy_battery;
    int policy_locked;
    int translucent_bars;
    int dynamic_blur;
} RuntimeCfg;

static void copy_str(char *dst, size_t sz, const char *src) {
    if (!dst || sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= sz) n = sz - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int parse_bool_word(const char *v) {
    return v && (strcmp(v, "on") == 0 || strcmp(v, "1") == 0 || strcmp(v, "true") == 0);
}

static uint32_t parse_u32_clamped(const char *s, uint32_t lo, uint32_t hi, uint32_t fb) {
    if (!s || !*s) return fb;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (!end || end == s) return fb;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return (uint32_t)v;
}

static const char *fit_name(uint32_t code) {
    if (code == 1) return "fit";
    if (code == 2) return "center";
    return "fill";
}

static const char *worker_name(int32_t w) {
    if (w == 1) return "shm_static";
    if (w == 2) return "gpu_parallax";
    if (w == 3) return "gpu_video";
    return "stopped";
}

static const char *kind_name(int32_t k) {
    if (k == 1) return "parallax";
    if (k == 2) return "video";
    if (k == 3) return "shader";
    return "static";
}

static void sync_bars_conf(const RuntimeCfg *cfg) {
    char buf[160];
    int n = snprintf(buf, sizeof(buf),
                     "translucent_bars=%d\ndynamic_blur=%d\nmode=%s\n",
                     cfg->translucent_bars ? 1 : 0,
                     cfg->dynamic_blur ? 1 : 0,
                     purr_core_bar_accent_name(cfg->translucent_bars, cfg->dynamic_blur));
    if (n > 0) (void)purr_ipc_write_config("bars.conf", (const uint8_t *)buf, (uint64_t)n);
}

static void load_bars_conf(RuntimeCfg *cfg) {
    uint8_t buf[512];
    int32_t n = purr_ipc_read_config("bars.conf", buf, sizeof(buf) - 1);
    if (n <= 0) return;
    buf[n] = '\0';
    char *save = NULL;
    for (char *line = strtok_r((char *)buf, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        while (*line && isspace((unsigned char)*line)) line++;
        if (strncmp(line, "translucent_bars=", 17) == 0)
            cfg->translucent_bars = parse_bool_word(line + 17);
        else if (strncmp(line, "dynamic_blur=", 13) == 0)
            cfg->dynamic_blur = parse_bool_word(line + 13);
    }
}

static void format_status(
    char *out, size_t out_sz,
    const purrallax_core_abi_PurrEngineC *s, const RuntimeCfg *cfg,
    const char *media, const char *depth, int32_t pid) {
    snprintf(
        out, out_sz,
        "kind=%s worker=%s pid=%d idle=%d fullscreen=%d occluded=%d locked=%d battery=%d "
        "depth_pct=%u speed_pct=%u fps=%u fit=%s "
        "pol_fs=%d pol_occ=%d pol_bat=%d pol_lck=%d "
        "translucent_bars=%d dynamic_blur=%d bar_mode=%s media=%s depth=%s\n",
        kind_name(s->kind), worker_name(s->worker), pid, s->idle ? 1 : 0,
        s->fullscreen ? 1 : 0, s->occluded ? 1 : 0, s->locked ? 1 : 0, s->battery_saver ? 1 : 0,
        cfg->depth_pct, cfg->speed_pct, cfg->max_fps, fit_name(cfg->fit_mode),
        cfg->policy_fullscreen ? 1 : 0, cfg->policy_occluded ? 1 : 0,
        cfg->policy_battery ? 1 : 0, cfg->policy_locked ? 1 : 0,
        cfg->translucent_bars ? 1 : 0, cfg->dynamic_blur ? 1 : 0,
        purr_core_bar_accent_name(cfg->translucent_bars, cfg->dynamic_blur),
        media, depth);
}

static void forward_line(const char *line) {
    if (purr_ipc_worker_pid() > 0 && line && line[0]) {
        (void)purr_ipc_send_worker((const uint8_t *)line, (uint64_t)strlen(line));
    }
}

static int ends_with_ppm(const char *s) {
    size_t n = s ? strlen(s) : 0;
    return n >= 4 && strcmp(s + n - 4, ".ppm") == 0;
}

static void apply_actions(
    int32_t mask, int32_t kind, const char *render_bin,
    const char *media, const char *depth, const char *poster,
    const RuntimeCfg *cfg, int32_t *timeout_ms, int *video_paused,
    int in_place_pause, char *err, size_t err_sz) {
    err[0] = '\0';
    if (mask & 64) *timeout_ms = -1; /* CancelIdleSleep */
    if (mask & 1) { /* StopGpuWorker */
        if (in_place_pause && kind == 2 && purr_ipc_worker_pid() > 0) {
            forward_line("pause on\n");
            *video_paused = 1;
        } else {
            purr_ipc_stop_worker();
            *video_paused = 0;
        }
    }
    if (mask & 2) { /* UploadShmStatic */
        const char *sp = poster[0] ? poster : media;
        (void)purr_ipc_shm_commit_best((sp[0] && ends_with_ppm(sp)) ? sp : "");
    }
    if (mask & 4) { /* StartGpuParallax */
        *video_paused = 0;
        purr_shm_clear();
        int32_t pid = purr_ipc_spawn_worker(
            render_bin, "parallax", media, depth,
            cfg->max_fps, cfg->depth_pct, cfg->speed_pct, cfg->fit_mode);
        if (pid < 0) snprintf(err, err_sz, "err failed to spawn parallax worker pid=%d\n", pid);
    }
    if (mask & 8) { /* StartGpuVideo */
        if (*video_paused && purr_ipc_worker_pid() > 0) {
            forward_line("pause off\n");
            *video_paused = 0;
        } else {
            *video_paused = 0;
            purr_shm_clear();
            int32_t pid = purr_ipc_spawn_worker(
                render_bin, "video", media, "",
                cfg->max_fps, cfg->depth_pct, cfg->speed_pct, cfg->fit_mode);
            if (pid < 0) snprintf(err, err_sz, "err failed to spawn video worker pid=%d\n", pid);
        }
    }
    if (mask & 32) *timeout_ms = 5000; /* ScheduleIdleSleep */
}

int main(int argc, char **argv) {
    const char *render_bin = (argc > 1) ? argv[1] : "./purrallax-render";
    int32_t rc = purr_ipc_listen();
    if (rc != 0) {
        fprintf(stdout, "purrallaxd: listen failed rc=%d\n", rc);
        fflush(stdout);
        return 1;
    }

    purrallax_core_abi_PurrEngineC st;
    purr_core_engine_init(&st);
    RuntimeCfg cfg = {
        .depth_pct = 45, .speed_pct = 30, .max_fps = 0, .fit_mode = 0,
        .policy_fullscreen = 1, .policy_occluded = 1, .policy_battery = 1, .policy_locked = 1,
        .translucent_bars = 0, .dynamic_blur = 0,
    };
    load_bars_conf(&cfg);

    char media[1024] = "";
    char depth[1024] = "";
    char poster[1024] = "";
    int raw_fullscreen = 0, raw_occluded = 0, raw_locked = 0, raw_battery = 0;
    int user_paused = 0, video_paused = 0;
    int32_t timeout_ms = -1;
    int running = 1;
    uint8_t buf[2048];

    while (running) {
        int32_t n = purr_ipc_wait_cmd(buf, sizeof(buf) - 1, timeout_ms);
        if (n == -2) {
            running = 0;
        } else if (n == 0) {
            if (timeout_ms > 0) {
                int32_t mask = purr_core_engine_step(&st, 2, 0); /* IdleTimeout */
                char err[160];
                apply_actions(mask, st.kind, render_bin, media, depth, poster, &cfg, &timeout_ms, &video_paused, 0, err, sizeof(err));
                timeout_ms = -1;
            }
        } else if (n > 0) {
            buf[n] = '\0';
            while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) buf[--n] = '\0';
            char *line = (char *)buf;
            while (*line && isspace((unsigned char)*line)) line++;

            char *parts[8] = {0};
            int np = 0;
            char line_copy[2048];
            copy_str(line_copy, sizeof(line_copy), line);
            char *sp = NULL;
            for (char *tok = strtok_r(line_copy, " ", &sp); tok && np < 8; tok = strtok_r(NULL, " ", &sp)) {
                parts[np++] = tok;
            }
            const char *cmd = (np > 0) ? parts[0] : "";
            char reply[2560] = "ok\n";
            char fwd[256] = "";
            int has_sig = 0;
            int32_t sig_code = 0;
            uint64_t sig_arg = 0;

            if (strcmp(cmd, "quit") == 0) {
                copy_str(reply, sizeof(reply), "bye\n");
                running = 0;
            } else if (strcmp(cmd, "status") == 0) {
                format_status(reply, sizeof(reply), &st, &cfg, media, depth, purr_ipc_worker_pid());
            } else if (strcmp(cmd, "idle") == 0) {
                has_sig = 1; sig_code = 2;
            } else if (strcmp(cmd, "pause") == 0) {
                user_paused = 1;
                has_sig = 1; sig_code = 4; sig_arg = 1;
            } else if (strcmp(cmd, "resume") == 0) {
                user_paused = 0;
                has_sig = 1; sig_code = 4; sig_arg = ((raw_occluded && cfg.policy_occluded) || (raw_fullscreen && cfg.policy_fullscreen)) ? 1 : 0;
            } else if (strcmp(cmd, "fullscreen") == 0 && np > 1) {
                raw_fullscreen = parse_bool_word(parts[1]);
                has_sig = 1; sig_code = 3; sig_arg = (raw_fullscreen && cfg.policy_fullscreen) ? 1 : 0;
            } else if (strcmp(cmd, "occluded") == 0 && np > 1) {
                raw_occluded = parse_bool_word(parts[1]);
                has_sig = 1; sig_code = 4; sig_arg = ((raw_occluded && cfg.policy_occluded) || user_paused) ? 1 : 0;
            } else if (strcmp(cmd, "lock") == 0 && np > 1) {
                raw_locked = parse_bool_word(parts[1]);
                has_sig = 1; sig_code = 5; sig_arg = (raw_locked && cfg.policy_locked) ? 1 : 0;
            } else if (strcmp(cmd, "battery") == 0 && np > 1) {
                raw_battery = parse_bool_word(parts[1]);
                has_sig = 1; sig_code = 6; sig_arg = (raw_battery && cfg.policy_battery) ? 1 : 0;
            } else if (strcmp(cmd, "policy") == 0 && np > 2) {
                const char *pk = parts[1];
                int on = parse_bool_word(parts[2]);
                if (strcmp(pk, "fullscreen") == 0) {
                    cfg.policy_fullscreen = on;
                    has_sig = 1; sig_code = 3; sig_arg = (raw_fullscreen && on) ? 1 : 0;
                } else if (strcmp(pk, "occluded") == 0 || strcmp(pk, "covered") == 0) {
                    cfg.policy_occluded = on;
                    has_sig = 1; sig_code = 4; sig_arg = ((raw_occluded && on) || user_paused) ? 1 : 0;
                } else if (strcmp(pk, "battery") == 0) {
                    cfg.policy_battery = on;
                    has_sig = 1; sig_code = 6; sig_arg = (raw_battery && on) ? 1 : 0;
                } else if (strcmp(pk, "locked") == 0 || strcmp(pk, "lock") == 0) {
                    cfg.policy_locked = on;
                    has_sig = 1; sig_code = 5; sig_arg = (raw_locked && on) ? 1 : 0;
                }
            } else if (strcmp(cmd, "config") == 0 && np > 2) {
                const char *ck = parts[1];
                if (strcmp(ck, "depth") == 0) {
                    cfg.depth_pct = parse_u32_clamped(parts[2], 0, 100, 45);
                    snprintf(fwd, sizeof(fwd), "depth %u\n", cfg.depth_pct);
                } else if (strcmp(ck, "speed") == 0) {
                    cfg.speed_pct = parse_u32_clamped(parts[2], 0, 100, 30);
                    snprintf(fwd, sizeof(fwd), "speed %u\n", cfg.speed_pct);
                } else if (strcmp(ck, "fps") == 0) {
                    unsigned long rf = strtoul(parts[2], NULL, 10);
                    cfg.max_fps = (rf == 0UL) ? 0u : (rf > 240UL ? 240u : (uint32_t)rf);
                    snprintf(fwd, sizeof(fwd), "fps %u\n", cfg.max_fps);
                } else if (strcmp(ck, "fit") == 0) {
                    cfg.fit_mode = (strcmp(parts[2], "fit") == 0) ? 1u : (strcmp(parts[2], "center") == 0 ? 2u : 0u);
                    snprintf(fwd, sizeof(fwd), "fit %u\n", cfg.fit_mode);
                } else if (strcmp(ck, "translucent_bars") == 0) {
                    cfg.translucent_bars = parse_bool_word(parts[2]);
                    sync_bars_conf(&cfg);
                } else if (strcmp(ck, "dynamic_blur") == 0) {
                    cfg.dynamic_blur = parse_bool_word(parts[2]);
                    sync_bars_conf(&cfg);
                }
                if (fwd[0]) forward_line(fwd);
                format_status(reply, sizeof(reply), &st, &cfg, media, depth, purr_ipc_worker_pid());
            } else if (strcmp(cmd, "pointer") == 0 && np > 2) {
                has_sig = 1; sig_code = 1;
                snprintf(fwd, sizeof(fwd), "ptr %s %s\n", parts[1], parts[2]);
            } else if (strcmp(cmd, "set") == 0 && np > 2) {
                const char *ka = parts[1];
                uint32_t check_fps = (cfg.max_fps == 0u) ? 60u : cfg.max_fps;
                if (strcmp(ka, "static") == 0) {
                    if (purr_core_validate_manifest("cli", 0, parts[2], "", check_fps, 0.0) == PURR_ME_OK) {
                        copy_str(media, sizeof(media), parts[2]);
                        depth[0] = '\0'; poster[0] = '\0';
                        purr_ipc_stop_worker(); purr_ipc_clear_resume(); video_paused = 0;
                        st.worker = 0; has_sig = 1; sig_code = 0; sig_arg = 0;
                    } else copy_str(reply, sizeof(reply), "err invalid static manifest\n");
                } else if (strcmp(ka, "parallax") == 0 && np > 3) {
                    if (purr_core_validate_manifest("cli", 1, parts[2], parts[3], check_fps, (double)cfg.depth_pct * 0.01) == PURR_ME_OK) {
                        copy_str(media, sizeof(media), parts[2]);
                        copy_str(depth, sizeof(depth), parts[3]);
                        poster[0] = '\0';
                        purr_ipc_stop_worker(); purr_ipc_clear_resume(); video_paused = 0;
                        st.worker = 0; has_sig = 1; sig_code = 0; sig_arg = 1;
                    } else copy_str(reply, sizeof(reply), "err invalid parallax manifest\n");
                } else if (strcmp(ka, "video") == 0) {
                    if (purr_core_validate_manifest("cli", 2, parts[2], "", check_fps, 0.0) == PURR_ME_OK) {
                        copy_str(media, sizeof(media), parts[2]);
                        depth[0] = '\0';
                        copy_str(poster, sizeof(poster), (np > 3) ? parts[3] : "");
                        purr_ipc_stop_worker(); purr_ipc_clear_resume(); video_paused = 0;
                        st.worker = 0; has_sig = 1; sig_code = 0; sig_arg = 2;
                    } else copy_str(reply, sizeof(reply), "err invalid video manifest\n");
                } else {
                    copy_str(reply, sizeof(reply), "err usage: set static <ppm> | set parallax <ppm> <pgm> | set video <mp4> [poster.ppm]\n");
                }
            } else {
                copy_str(reply, sizeof(reply), "err unknown command\n");
            }

            if (has_sig) {
                int allow_in_place = (strcmp(cmd, "set") != 0 && strcmp(cmd, "quit") != 0);
                int32_t mask = purr_core_engine_step(&st, sig_code, sig_arg);
                char err[160];
                apply_actions(mask, st.kind, render_bin, media, depth, poster, &cfg, &timeout_ms, &video_paused, allow_in_place, err, sizeof(err));
                if (err[0]) copy_str(reply, sizeof(reply), err);
                if (fwd[0]) forward_line(fwd);
                if (strcmp(reply, "ok\n") == 0)
                    format_status(reply, sizeof(reply), &st, &cfg, media, depth, purr_ipc_worker_pid());
            }

            (void)purr_ipc_reply((const uint8_t *)reply, (uint64_t)strlen(reply));
        }
    }

    purr_shm_clear();
    purr_ipc_close();
    return 0;
}
