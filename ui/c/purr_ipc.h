/* SPDX-License-Identifier: MIT
 * Purrallax C11 Studio — Unix socket IPC, detached daemon launcher,
 * ffmpeg staging/posters, KDE/X11 integration, and tray control.
 */
#ifndef PURR_STUDIO_IPC_H
#define PURR_STUDIO_IPC_H

#include "purr_config.h"
#include <stdbool.h>
#include <stddef.h>

void purr_daemon_sock_path(const char *target_conn, int target_idx, char *out, size_t sz);
bool purr_ipc_send(const char *sock_path, const char *cmd, char *resp, size_t resp_sz);
bool purr_ipc_send_target(const char *target_conn, int target_idx, const char *cmd, char *resp, size_t resp_sz);
bool purr_ipc_broadcast(const char *cmd, char *last_resp, size_t resp_sz);
int  purr_ipc_count_active(void);
bool purr_ipc_is_any_paused(void);

bool purr_daemon_ensure(const char *target_conn, int target_idx, char *err, size_t err_sz);
void purr_daemon_stop(const char *target_conn, int target_idx);
void purr_daemon_stop_all(bool restore_bg);
void purr_spawn_tray(void);
void purr_ensure_kde_watcher(void);
void purr_restore_widgets(void);

/* Stage media into <daemon_cwd>/active_pack/, optionally downscaling video >max_h. */
bool purr_stage_media(const char *src_path, const char *kind, bool downscale_1080p,
                      int max_h, char *out_rel, size_t rel_sz,
                      char *out_poster_ppm_rel, size_t ppm_sz,
                      char *out_poster_png, size_t png_sz,
                      char *err, size_t err_sz);

bool purr_apply_item_headless(PurrConfig *cfg, const char *media_path, const char *depth_path,
                              const char *kind, const char *target_conn,
                              char *err, size_t err_sz);

void purr_push_bars_ipc(const PurrConfig *cfg);
void purr_run_restore(PurrConfig *cfg);

bool purr_is_video_ext(const char *path);
bool purr_is_image_ext(const char *path);
bool purr_http_get_to_mem(const char *url, GByteArray *out, long timeout_sec, char *err, size_t err_sz);
bool purr_http_get_to_file(const char *url, const char *dst_path, const char *expected_sha256,
                           long timeout_sec, char *err, size_t err_sz);
bool purr_sha256_file(const char *path, char out_hex[65]);

#endif /* PURR_STUDIO_IPC_H */
