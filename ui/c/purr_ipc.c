/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include "purr_ipc.h"

#include <ctype.h>
#include <curl/curl.h>
#include <dirent.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static void sanitize_conn(const char *in, char *out, size_t sz) {
    size_t j = 0;
    for (size_t i = 0; in && in[i] && j + 1 < sz; i++) {
        unsigned char c = (unsigned char)in[i];
        out[j++] = (isalnum(c) || c == '.' || c == '_' || c == '-') ? (char)c : '_';
    }
    out[j] = '\0';
}

bool purr_is_video_ext(const char *path) {
    if (!path) return false;
    const char *dot = strrchr(path, '.');
    if (!dot) return false;
    return g_ascii_strcasecmp(dot, ".mp4") == 0 ||
           g_ascii_strcasecmp(dot, ".mkv") == 0 ||
           g_ascii_strcasecmp(dot, ".webm") == 0 ||
           g_ascii_strcasecmp(dot, ".mov") == 0 ||
           g_ascii_strcasecmp(dot, ".avi") == 0;
}

bool purr_is_image_ext(const char *path) {
    if (!path) return false;
    const char *dot = strrchr(path, '.');
    if (!dot) return false;
    return g_ascii_strcasecmp(dot, ".ppm") == 0 ||
           g_ascii_strcasecmp(dot, ".png") == 0 ||
           g_ascii_strcasecmp(dot, ".jpg") == 0 ||
           g_ascii_strcasecmp(dot, ".jpeg") == 0 ||
           g_ascii_strcasecmp(dot, ".webp") == 0;
}

void purr_daemon_sock_path(const char *target_conn, int target_idx, char *out, size_t sz) {
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    const char *base = (xdg && xdg[0]) ? xdg : "/tmp";
    char prefix[64];
    if (xdg && xdg[0]) g_strlcpy(prefix, "purrallax", sizeof(prefix));
    else snprintf(prefix, sizeof(prefix), "purrallax-%ld", (long)getuid());

    if (target_conn && target_conn[0]) {
        char safe[64];
        sanitize_conn(target_conn, safe, sizeof(safe));
        snprintf(out, sz, "%s/%s-m-%s.sock", base, prefix, safe);
    } else if (target_idx >= 0) {
        snprintf(out, sz, "%s/%s-m%d.sock", base, prefix, target_idx);
    } else {
        snprintf(out, sz, "%s/%s.sock", base, prefix);
    }
}

bool purr_ipc_send(const char *sock_path, const char *cmd, char *resp, size_t resp_sz) {
    if (resp && resp_sz > 0) resp[0] = '\0';
    if (!sock_path || !g_file_test(sock_path, G_FILE_TEST_EXISTS)) return false;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(sock_path) >= sizeof(addr.sun_path)) { close(fd); return false; }
    strcpy(addr.sun_path, sock_path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) { close(fd); return false; }
    char *line = g_strdup_printf("%s\n", cmd);
    size_t len = strlen(line);
    bool ok = (write(fd, line, len) == (ssize_t)len);
    g_free(line);
    if (ok && resp && resp_sz > 1) {
        ssize_t r = read(fd, resp, resp_sz - 1);
        if (r > 0) {
            resp[r] = '\0';
            g_strstrip(resp);
        }
    }
    close(fd);
    return ok;
}

bool purr_ipc_send_target(const char *target_conn, int target_idx, const char *cmd, char *resp, size_t resp_sz) {
    char sp[256];
    purr_daemon_sock_path(target_conn, target_idx, sp, sizeof(sp));
    return purr_ipc_send(sp, cmd, resp, resp_sz);
}

static bool is_wp_sock(const char *fn) {
    size_t l = strlen(fn);
    if (l < 6 || strcmp(fn + l - 5, ".sock") != 0) return false;
    return strcmp(fn, "purrallax.sock") == 0 || strncmp(fn, "purrallax-m", 11) == 0;
}

bool purr_ipc_broadcast(const char *cmd, char *last_resp, size_t resp_sz) {
    if (last_resp && resp_sz > 0) last_resp[0] = '\0';
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    const char *rt = (xdg && xdg[0]) ? xdg : "/tmp";
    DIR *d = opendir(rt);
    if (!d) return false;
    bool any = false;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!is_wp_sock(de->d_name)) continue;
        char sp[512];
        snprintf(sp, sizeof(sp), "%s/%s", rt, de->d_name);
        if (purr_ipc_send(sp, cmd, last_resp, resp_sz)) any = true;
    }
    closedir(d);
    return any;
}

int purr_ipc_count_active(void) {
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    const char *rt = (xdg && xdg[0]) ? xdg : "/tmp";
    DIR *d = opendir(rt);
    if (!d) return 0;
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!is_wp_sock(de->d_name)) continue;
        char sp[512], resp[512];
        snprintf(sp, sizeof(sp), "%s/%s", rt, de->d_name);
        if (purr_ipc_send(sp, "status", resp, sizeof(resp))) n++;
    }
    closedir(d);
    return n;
}

bool purr_ipc_is_any_paused(void) {
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    const char *rt = (xdg && xdg[0]) ? xdg : "/tmp";
    DIR *d = opendir(rt);
    if (!d) return false;
    bool saw = false, active = false;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!is_wp_sock(de->d_name)) continue;
        char sp[512], resp[2048];
        snprintf(sp, sizeof(sp), "%s/%s", rt, de->d_name);
        if (!purr_ipc_send(sp, "status", resp, sizeof(resp))) continue;
        saw = true;
        if (strstr(resp, "worker=gpu_video") || strstr(resp, "worker=gpu_parallax"))
            active = true;
    }
    closedir(d);
    return saw && !active;
}

static void spawn_detached_in(const char *cwd, char **argv, char **envp) {
    GSpawnFlags flags = G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL | G_SPAWN_SEARCH_PATH;
    g_spawn_async(cwd, argv, envp, flags, NULL, NULL, NULL, NULL);
}

static void spawn_daemon_detached(const char *daemon_bin, const char *render_bin, const char *cwd,
                                  const char *target_conn, int target_idx) {
    g_mkdir_with_parents(cwd, 0755);
    char sp[256];
    purr_daemon_sock_path(target_conn, target_idx, sp, sizeof(sp));
    char safe[64], unit[128];
    if (target_conn && target_conn[0]) {
        sanitize_conn(target_conn, safe, sizeof(safe));
        snprintf(unit, sizeof(unit), "purrallaxd-m-%s", safe);
    } else if (target_idx >= 0) {
        snprintf(unit, sizeof(unit), "purrallaxd-m%d", target_idx);
    } else {
        snprintf(unit, sizeof(unit), "purrallaxd-%ld", (long)getpid());
    }

    bool kde = purr_is_kde_session();
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    char frame_sock[256];
    snprintf(frame_sock, sizeof(frame_sock), "%s/purrallax-frame.sock", (xdg && xdg[0]) ? xdg : "/tmp");

    char *sysrun = g_find_program_in_path("systemd-run");
    if (sysrun) {
        GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
        g_ptr_array_add(a, g_strdup(sysrun));
        g_ptr_array_add(a, g_strdup("--user"));
        g_ptr_array_add(a, g_strdup("--quiet"));
        g_ptr_array_add(a, g_strdup("--collect"));
        g_ptr_array_add(a, g_strdup_printf("--unit=%s", unit));
        g_ptr_array_add(a, g_strdup_printf("--working-directory=%s", cwd));
        const char *env_keys[] = {
            "WAYLAND_DISPLAY", "DISPLAY", "XDG_RUNTIME_DIR", "XDG_CURRENT_DESKTOP",
            "XDG_SESSION_TYPE", "XDG_SESSION_DESKTOP", "DBUS_SESSION_BUS_ADDRESS",
            "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "HOME", "USER",
            "LANG", "LC_ALL", "PURR_HEADLESS", "PURR_ALLOW_UNANCHORED", "LIBVA_DRIVER_NAME",
            NULL
        };
        for (int i = 0; env_keys[i]; i++) {
            const char *v = g_getenv(env_keys[i]);
            if (v && v[0]) g_ptr_array_add(a, g_strdup_printf("--setenv=%s=%s", env_keys[i], v));
        }
        if (kde) g_ptr_array_add(a, g_strdup_printf("--setenv=PURR_FRAME_SOCK=%s", frame_sock));
        if (target_conn && target_conn[0]) {
            g_ptr_array_add(a, g_strdup_printf("--setenv=PURR_SOCK=%s", sp));
            g_ptr_array_add(a, g_strdup_printf("--setenv=PURR_CONNECTOR=%s", target_conn));
            g_ptr_array_add(a, g_strdup("--setenv=PURR_ARRANGE=duplicate"));
        } else if (target_idx >= 0) {
            g_ptr_array_add(a, g_strdup_printf("--setenv=PURR_SOCK=%s", sp));
            g_ptr_array_add(a, g_strdup_printf("--setenv=PURR_MONITOR=%d", target_idx));
            g_ptr_array_add(a, g_strdup("--setenv=PURR_ARRANGE=duplicate"));
        }
        g_ptr_array_add(a, g_strdup(daemon_bin));
        g_ptr_array_add(a, g_strdup(render_bin));
        g_ptr_array_add(a, NULL);
        gint rc = -1;
        gboolean ok = g_spawn_sync(NULL, (char **)a->pdata, NULL,
                                   G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                                   NULL, NULL, NULL, NULL, &rc, NULL);
        g_ptr_array_free(a, TRUE);
        g_free(sysrun);
        if (ok && rc == 0) return;
    }

    char **envp = g_get_environ();
    if (kde) envp = g_environ_setenv(envp, "PURR_FRAME_SOCK", frame_sock, TRUE);
    if (target_conn && target_conn[0]) {
        envp = g_environ_setenv(envp, "PURR_SOCK", sp, TRUE);
        envp = g_environ_setenv(envp, "PURR_CONNECTOR", target_conn, TRUE);
        envp = g_environ_unsetenv(envp, "PURR_MONITOR");
        envp = g_environ_setenv(envp, "PURR_ARRANGE", "duplicate", TRUE);
    } else if (target_idx >= 0) {
        char mb[16];
        snprintf(mb, sizeof(mb), "%d", target_idx);
        envp = g_environ_setenv(envp, "PURR_SOCK", sp, TRUE);
        envp = g_environ_setenv(envp, "PURR_MONITOR", mb, TRUE);
        envp = g_environ_unsetenv(envp, "PURR_CONNECTOR");
        envp = g_environ_setenv(envp, "PURR_ARRANGE", "duplicate", TRUE);
    }
    char *argv[] = { (char *)daemon_bin, (char *)render_bin, NULL };
    spawn_detached_in(cwd, argv, envp);
    g_strfreev(envp);
}

bool purr_daemon_ensure(const char *target_conn, int target_idx, char *err, size_t err_sz) {
    char sp[256], resp[256];
    purr_daemon_sock_path(target_conn, target_idx, sp, sizeof(sp));
    if (purr_ipc_send(sp, "status", resp, sizeof(resp))) return true;
    char cwd[512], bdir[512], dbin[640], rbin[640];
    purr_cfg_get_paths(NULL, 0, cwd, sizeof(cwd), bdir, sizeof(bdir));
    snprintf(dbin, sizeof(dbin), "%s/purrallaxd", bdir);
    snprintf(rbin, sizeof(rbin), "%s/purrallax-render", bdir);
    if (access(dbin, X_OK) != 0 || access(rbin, X_OK) != 0) {
        if (err && err_sz) snprintf(err, err_sz, "Missing daemon binaries in %s", bdir);
        return false;
    }
    spawn_daemon_detached(dbin, rbin, cwd, target_conn, target_idx);
    for (int i = 0; i < 30; i++) {
        usleep(60000);
        if (purr_ipc_send(sp, "status", resp, sizeof(resp))) return true;
    }
    if (err && err_sz) snprintf(err, err_sz, "purrallaxd failed to open socket");
    return false;
}

void purr_daemon_stop(const char *target_conn, int target_idx) {
    char sp[256], resp[128];
    purr_daemon_sock_path(target_conn, target_idx, sp, sizeof(sp));
    if (!g_file_test(sp, G_FILE_TEST_EXISTS)) return;
    purr_ipc_send(sp, "quit", resp, sizeof(resp));
    for (int i = 0; i < 20; i++) {
        usleep(50000);
        if (!g_file_test(sp, G_FILE_TEST_EXISTS)) break;
    }
}

void purr_daemon_stop_all(bool restore_bg) {
    char bdir[512], tbin[640];
    purr_cfg_get_paths(NULL, 0, NULL, 0, bdir, sizeof(bdir));
    snprintf(tbin, sizeof(tbin), "%s/purrallax-tray", bdir);
    if (access(tbin, X_OK) == 0 && restore_bg) {
        char *argv[] = { tbin, "--stop-all", NULL };
        g_spawn_sync(NULL, argv, NULL,
                     G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                     NULL, NULL, NULL, NULL, NULL, NULL);
        return;
    }
    (void)purr_ipc_broadcast("quit", NULL, 0);
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    char ws[256];
    snprintf(ws, sizeof(ws), "%s/purrallax-widgets.sock", (xdg && xdg[0]) ? xdg : "/tmp");
    (void)purr_ipc_send(ws, "quit", NULL, 0);
}

void purr_spawn_tray(void) {
    char bdir[512], tbin[640];
    purr_cfg_get_paths(NULL, 0, NULL, 0, bdir, sizeof(bdir));
    snprintf(tbin, sizeof(tbin), "%s/purrallax-tray", bdir);
    if (access(tbin, X_OK) != 0) return;
    char *argv[] = { tbin, NULL };
    spawn_detached_in(NULL, argv, NULL);
}

void purr_ensure_kde_watcher(void) {
    if (!purr_is_kde_session()) return;
    char bdir[512], wbin[640];
    purr_cfg_get_paths(NULL, 0, NULL, 0, bdir, sizeof(bdir));
    snprintf(wbin, sizeof(wbin), "%s/purrallax-kde-watch", bdir);
    if (access(wbin, X_OK) != 0) return;
    char *argv[] = { wbin, NULL };
    spawn_detached_in(NULL, argv, NULL);
}

void purr_restore_widgets(void) {
    char cdir[512], wconf[640], bdir[512], wbin[640];
    purr_cfg_get_paths(cdir, sizeof(cdir), NULL, 0, bdir, sizeof(bdir));
    snprintf(wconf, sizeof(wconf), "%s/widgets.conf", cdir);
    FILE *f = fopen(wconf, "r");
    if (!f) return;
    bool has_en = false;
    char line[2048];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p || *p == '#' || *p == '@') continue;
        char *tab = strchr(p, '\t');
        if (tab && tab[1] == '1') { has_en = true; break; }
    }
    fclose(f);
    if (!has_en) return;
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    char ws[256], resp[256];
    snprintf(ws, sizeof(ws), "%s/purrallax-widgets.sock", (xdg && xdg[0]) ? xdg : "/tmp");
    if (purr_ipc_send(ws, "status", resp, sizeof(resp))) {
        purr_ipc_send(ws, "reload", NULL, 0);
        return;
    }
    snprintf(wbin, sizeof(wbin), "%s/purrallax-widgets", bdir);
    if (access(wbin, X_OK) != 0) return;
    char *argv[] = { wbin, NULL };
    spawn_detached_in(NULL, argv, NULL);
}

static bool probe_video_size(const char *path, int *w, int *h) {
    *w = 0; *h = 0;
    char *argv[] = {
        "ffprobe", "-v", "error", "-select_streams", "v:0",
        "-show_entries", "stream=width,height", "-of", "csv=s=x:p=0",
        (char *)path, NULL
    };
    char *out = NULL;
    gint rc = 0;
    if (!g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, &out, NULL, &rc, NULL) || rc != 0 || !out) {
        g_free(out);
        return false;
    }
    sscanf(out, "%dx%d", w, h);
    g_free(out);
    return *w > 0 && *h > 0;
}

static void file_slug(const char *src, char *out, size_t sz) {
    char *bn = g_path_get_basename(src);
    char *dot = strrchr(bn, '.');
    if (dot) *dot = '\0';
    char *hex = g_compute_checksum_for_string(G_CHECKSUM_SHA256, src, -1);
    char clean[96];
    size_t j = 0;
    for (size_t i = 0; bn[i] && j + 1 < sizeof(clean); i++) {
        unsigned char c = (unsigned char)bn[i];
        clean[j++] = (isalnum(c) || c == '-' || c == '_' || c == '.') ? (char)c : '_';
    }
    clean[j] = '\0';
    snprintf(out, sz, "%s_%.8s", clean, hex ? hex : "00000000");
    g_free(hex);
    g_free(bn);
}

bool purr_stage_media(const char *src_path, const char *kind, bool downscale_1080p,
                      int max_h, char *out_rel, size_t rel_sz,
                      char *out_poster_ppm_rel, size_t ppm_sz,
                      char *out_poster_png, size_t png_sz,
                      char *err, size_t err_sz) {
    if (!src_path || !g_file_test(src_path, G_FILE_TEST_IS_REGULAR)) {
        if (err && err_sz) snprintf(err, err_sz, "File not found: %s", src_path ? src_path : "");
        return false;
    }
    char cwd[512], pack[640], slug[160];
    purr_cfg_get_paths(NULL, 0, cwd, sizeof(cwd), NULL, 0);
    snprintf(pack, sizeof(pack), "%s/active_pack", cwd);
    g_mkdir_with_parents(pack, 0755);
    file_slug(src_path, slug, sizeof(slug));

    if (strcmp(kind, "video") == 0) {
        const char *dot = strrchr(src_path, '.');
        const char *ext = dot ? dot : ".mp4";
        char dst[768], rel[300];
        bool transcode = false;
        if (downscale_1080p && max_h > 0) {
            int vw = 0, vh = 0;
            if (probe_video_size(src_path, &vw, &vh) && vh > max_h + 16)
                transcode = true;
        }
        if (transcode) {
            snprintf(rel, sizeof(rel), "active_pack/%s_%dp_v3.mp4", slug, max_h);
            snprintf(dst, sizeof(dst), "%s/%s", cwd, rel);
            if (!g_file_test(dst, G_FILE_TEST_IS_REGULAR)) {
                char tmp[800];
                snprintf(tmp, sizeof(tmp), "%s.tmp.mp4", dst);
                char vf[64];
                snprintf(vf, sizeof(vf), "scale=-2:%d", max_h);
                char *argv[] = {
                    "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
                    "-i", (char *)src_path, "-vf", vf,
                    "-c:v", "libx264", "-preset", "veryfast", "-crf", "18",
                    "-pix_fmt", "yuv420p", "-an", tmp, NULL
                };
                gint rc = -1;
                gboolean ok = g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL,
                                           NULL, NULL, NULL, NULL, &rc, NULL);
                if (ok && rc == 0 && g_file_test(tmp, G_FILE_TEST_IS_REGULAR)) {
                    rename(tmp, dst);
                } else {
                    unlink(tmp);
                    transcode = false;
                }
            }
        }
        if (!transcode) {
            snprintf(rel, sizeof(rel), "active_pack/%s%s", slug, ext);
            snprintf(dst, sizeof(dst), "%s/%s", cwd, rel);
            if (!g_file_test(dst, G_FILE_TEST_IS_REGULAR)) {
                unlink(dst);
                if (symlink(src_path, dst) != 0) {
                    char *data = NULL;
                    gsize dlen = 0;
                    if (!g_file_get_contents(src_path, &data, &dlen, NULL) ||
                        !g_file_set_contents(dst, data, (gssize)dlen, NULL)) {
                        g_free(data);
                        if (err && err_sz) snprintf(err, err_sz, "Failed to stage video");
                        return false;
                    }
                    g_free(data);
                }
            }
        }
        if (out_rel && rel_sz) g_strlcpy(out_rel, rel, rel_sz);

        char p_ppm[768], p_png[768], p_ppm_rel[300];
        snprintf(p_ppm_rel, sizeof(p_ppm_rel), "active_pack/%s_poster_f0.ppm", slug);
        snprintf(p_ppm, sizeof(p_ppm), "%s/%s", cwd, p_ppm_rel);
        snprintf(p_png, sizeof(p_png), "%s/active_pack/%s_poster_f0.png", cwd, slug);
        if (!g_file_test(p_ppm, G_FILE_TEST_IS_REGULAR)) {
            char *a1[] = { "ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-i", dst, "-frames:v", "1", p_ppm, NULL };
            g_spawn_sync(NULL, a1, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                         NULL, NULL, NULL, NULL, NULL, NULL);
        }
        if (!g_file_test(p_png, G_FILE_TEST_IS_REGULAR)) {
            char *a2[] = { "ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-i", dst, "-frames:v", "1", p_png, NULL };
            g_spawn_sync(NULL, a2, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                         NULL, NULL, NULL, NULL, NULL, NULL);
        }
        if (out_poster_ppm_rel && ppm_sz) g_strlcpy(out_poster_ppm_rel, p_ppm_rel, ppm_sz);
        if (out_poster_png && png_sz) g_strlcpy(out_poster_png, p_png, png_sz);
        return true;
    }

    /* Static / parallax image -> .ppm (and optional .png fallback) */
    const char *ext = (strcmp(kind, "pgm") == 0) ? ".pgm" : ".ppm";
    char rel[300], dst[768], png[768];
    snprintf(rel, sizeof(rel), "active_pack/%s%s", slug, ext);
    snprintf(dst, sizeof(dst), "%s/%s", cwd, rel);
    if (!g_file_test(dst, G_FILE_TEST_IS_REGULAR)) {
        char *a[] = { "ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-i", (char *)src_path, "-frames:v", "1", dst, NULL };
        gint rc = -1;
        g_spawn_sync(NULL, a, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                     NULL, NULL, NULL, NULL, &rc, NULL);
        if (rc != 0) {
            if (err && err_sz) snprintf(err, err_sz, "ffmpeg failed converting %s", src_path);
            return false;
        }
    }
    if (out_rel && rel_sz) g_strlcpy(out_rel, rel, rel_sz);
    snprintf(png, sizeof(png), "%s/active_pack/%s_bg.png", cwd, slug);
    if (strcmp(kind, "pgm") != 0 && !g_file_test(png, G_FILE_TEST_IS_REGULAR)) {
        char *a[] = { "ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-i", (char *)src_path, "-frames:v", "1", png, NULL };
        g_spawn_sync(NULL, a, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                     NULL, NULL, NULL, NULL, NULL, NULL);
    }
    if (out_poster_ppm_rel && ppm_sz) out_poster_ppm_rel[0] = '\0';
    if (out_poster_png && png_sz) g_strlcpy(out_poster_png, png, png_sz);
    return true;
}

void purr_push_bars_ipc(const PurrConfig *cfg) {
    char c1[64], c2[64], r1[1024] = "", r2[1024] = "";
    int trans = cfg->translucent_bars ? 1 : 0;
    int blur = (trans && cfg->dynamic_blur) ? 1 : 0;
    snprintf(c1, sizeof(c1), "config translucent_bars %d", trans);
    snprintf(c2, sizeof(c2), "config dynamic_blur %d", blur);
    bool ok1 = purr_ipc_broadcast(c1, r1, sizeof(r1));
    bool ok2 = purr_ipc_broadcast(c2, r2, sizeof(r2));
    if (!(ok1 && ok2 && strstr(r1, "translucent_bars=") && strstr(r2, "dynamic_blur=")))
        purr_cfg_write_bars_conf(cfg);
}

static bool apply_to_daemon(PurrConfig *cfg, const char *target_conn, int target_idx,
                            const char *media, const char *depth, const char *kind,
                            char *out_bg, size_t bg_sz, char *err, size_t err_sz) {
    if (!purr_daemon_ensure(target_conn, target_idx, err, err_sz)) return false;
    purr_ipc_send_target(target_conn, target_idx, "resume", NULL, 0);

    int max_h = cfg->downscale_1080p ? purr_max_monitor_height() : 0;
    char m_rel[300] = "", d_rel[300] = "", ppm_rel[300] = "", bg_png[768] = "";
    if (!purr_stage_media(media, kind, cfg->downscale_1080p, max_h, m_rel, sizeof(m_rel),
                          ppm_rel, sizeof(ppm_rel), bg_png, sizeof(bg_png), err, err_sz))
        return false;
    if (strcmp(kind, "parallax") == 0 && depth && depth[0]) {
        (void)purr_stage_media(depth, "pgm", false, 0, d_rel, sizeof(d_rel), NULL, 0, NULL, 0, NULL, 0);
    }
    if (out_bg && bg_sz) g_strlcpy(out_bg, bg_png, bg_sz);

    char cmd[1024];
    if (strcmp(kind, "video") == 0) snprintf(cmd, sizeof(cmd), "set video %s %s", m_rel, ppm_rel);
    else if (strcmp(kind, "parallax") == 0 && d_rel[0]) snprintf(cmd, sizeof(cmd), "set parallax %s %s", m_rel, d_rel);
    else snprintf(cmd, sizeof(cmd), "set static %s", m_rel);

    const char *fps = (g_ascii_strcasecmp(cfg->fps_cap, "Auto") == 0) ? "0" : cfg->fps_cap;
    char buf[128], fit_lo[32];
    g_strlcpy(fit_lo, cfg->fit, sizeof(fit_lo));
    for (char *p = fit_lo; *p; p++) *p = (char)tolower((unsigned char)*p);
    snprintf(buf, sizeof(buf), "config depth %d", cfg->depth); purr_ipc_send_target(target_conn, target_idx, buf, NULL, 0);
    snprintf(buf, sizeof(buf), "config speed %d", cfg->speed); purr_ipc_send_target(target_conn, target_idx, buf, NULL, 0);
    snprintf(buf, sizeof(buf), "config fit %s", fit_lo); purr_ipc_send_target(target_conn, target_idx, buf, NULL, 0);
    snprintf(buf, sizeof(buf), "config fps %s", fps); purr_ipc_send_target(target_conn, target_idx, buf, NULL, 0);
    snprintf(buf, sizeof(buf), "policy fullscreen %s", cfg->pause_fullscreen ? "on" : "off"); purr_ipc_send_target(target_conn, target_idx, buf, NULL, 0);
    snprintf(buf, sizeof(buf), "policy occluded %s", cfg->pause_covered ? "on" : "off"); purr_ipc_send_target(target_conn, target_idx, buf, NULL, 0);
    snprintf(buf, sizeof(buf), "policy battery %s", cfg->pause_battery ? "on" : "off"); purr_ipc_send_target(target_conn, target_idx, buf, NULL, 0);
    snprintf(buf, sizeof(buf), "policy locked %s", cfg->pause_locked ? "on" : "off"); purr_ipc_send_target(target_conn, target_idx, buf, NULL, 0);
    snprintf(buf, sizeof(buf), "config translucent_bars %d", cfg->translucent_bars ? 1 : 0); purr_ipc_send_target(target_conn, target_idx, buf, NULL, 0);
    snprintf(buf, sizeof(buf), "config dynamic_blur %d", (cfg->translucent_bars && cfg->dynamic_blur) ? 1 : 0); purr_ipc_send_target(target_conn, target_idx, buf, NULL, 0);

    char resp[2048] = "";
    bool ok = purr_ipc_send_target(target_conn, target_idx, cmd, resp, sizeof(resp));
    if (!ok || strncmp(resp, "err", 3) == 0) {
        if (err && err_sz) g_strlcpy(err, resp[0] ? resp : "IPC apply failed", err_sz);
        return false;
    }
    return true;
}

bool purr_apply_item_headless(PurrConfig *cfg, const char *media_path, const char *depth_path,
                              const char *kind, const char *target_conn,
                              char *err, size_t err_sz) {
    purr_cfg_write_display_conf(cfg);
    if (purr_is_kde_session()) {
        purr_ensure_kde_watcher();
        char bg[768] = "";
        bool ok = apply_to_daemon(cfg, NULL, -1, media_path, depth_path, kind, bg, sizeof(bg), err, err_sz);
        if (ok) {
            g_strlcpy(cfg->last_media, media_path, sizeof(cfg->last_media));
            g_strlcpy(cfg->last_depth, depth_path ? depth_path : "", sizeof(cfg->last_depth));
            g_strlcpy(cfg->last_kind, kind, sizeof(cfg->last_kind));
            purr_cfg_save(cfg);
        }
        return ok;
    }
    if (purr_is_x11_session()) {
        char bdir[512], xbin[640];
        purr_cfg_get_paths(NULL, 0, NULL, 0, bdir, sizeof(bdir));
        snprintf(xbin, sizeof(xbin), "%s/purrallax-x11", bdir);
        if (access(xbin, X_OK) != 0) {
            if (err && err_sz) g_strlcpy(err, "Missing purrallax-x11 binary", err_sz);
            return false;
        }
        char *argv[] = { xbin, (char *)media_path, NULL };
        spawn_detached_in(NULL, argv, NULL);
        g_strlcpy(cfg->last_media, media_path, sizeof(cfg->last_media));
        g_strlcpy(cfg->last_kind, kind, sizeof(cfg->last_kind));
        purr_cfg_save(cfg);
        return true;
    }

    const char *conn = (target_conn && target_conn[0]) ? target_conn : cfg->display_connector;
    if (conn && conn[0]) {
        /* Per-display mode pinned strictly by connector name. */
        char shared_sp[256];
        purr_daemon_sock_path(NULL, -1, shared_sp, sizeof(shared_sp));
        if (g_file_test(shared_sp, G_FILE_TEST_EXISTS)) purr_daemon_stop(NULL, -1);

        char bg[768] = "";
        if (!apply_to_daemon(cfg, conn, -1, media_path, depth_path, kind, bg, sizeof(bg), err, err_sz))
            return false;
        PurrDisplayAssign *a = g_new0(PurrDisplayAssign, 1);
        g_strlcpy(a->media, media_path, sizeof(a->media));
        g_strlcpy(a->depth, depth_path ? depth_path : "", sizeof(a->depth));
        g_strlcpy(a->kind, kind, sizeof(a->kind));
        g_strlcpy(a->bg, bg, sizeof(a->bg));
        g_hash_table_insert(cfg->display_assignments, g_strdup(conn), a);
        g_strlcpy(cfg->last_media, media_path, sizeof(cfg->last_media));
        g_strlcpy(cfg->last_depth, depth_path ? depth_path : "", sizeof(cfg->last_depth));
        g_strlcpy(cfg->last_kind, kind, sizeof(cfg->last_kind));
        purr_cfg_save(cfg);
        purr_apply_multi_static_bg(cfg);
        return true;
    }

    /* All Displays shared daemon mode */
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    const char *rt = (xdg && xdg[0]) ? xdg : "/tmp";
    DIR *d = opendir(rt);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "purrallax-m", 11) == 0 && strstr(de->d_name, ".sock")) {
                char sp[512];
                snprintf(sp, sizeof(sp), "%s/%s", rt, de->d_name);
                purr_ipc_send(sp, "quit", NULL, 0);
            }
        }
        closedir(d);
    }
    g_hash_table_remove_all(cfg->display_assignments);
    char bg[768] = "";
    if (!apply_to_daemon(cfg, NULL, -1, media_path, depth_path, kind, bg, sizeof(bg), err, err_sz))
        return false;
    g_strlcpy(cfg->last_media, media_path, sizeof(cfg->last_media));
    g_strlcpy(cfg->last_depth, depth_path ? depth_path : "", sizeof(cfg->last_depth));
    g_strlcpy(cfg->last_kind, kind, sizeof(cfg->last_kind));
    purr_cfg_save(cfg);
    if (bg[0]) purr_set_gnome_bg_image(cfg, bg);
    return true;
}

void purr_run_restore(PurrConfig *cfg) {
    if (g_hash_table_size(cfg->display_assignments) > 0 && !purr_is_kde_session() && !purr_is_x11_session()) {
        PurrDisplay ds[PURR_MAX_DISPLAYS];
        int nd = purr_displays_list(ds, PURR_MAX_DISPLAYS);
        for (int i = 0; i < nd; i++) {
            const PurrDisplayAssign *a = (const PurrDisplayAssign *)g_hash_table_lookup(cfg->display_assignments, ds[i].connector);
            if (!a || !a->media[0] || !g_file_test(a->media, G_FILE_TEST_IS_REGULAR)) continue;
            const char *kind = a->kind[0] ? a->kind : (purr_is_video_ext(a->media) ? "video" : "static");
            (void)purr_apply_item_headless(cfg, a->media, a->depth, kind, ds[i].connector, NULL, 0);
        }
        purr_apply_multi_static_bg(cfg);
    } else if (cfg->last_media[0] && g_file_test(cfg->last_media, G_FILE_TEST_IS_REGULAR)) {
        const char *kind = cfg->last_kind[0] ? cfg->last_kind : (purr_is_video_ext(cfg->last_media) ? "video" : "static");
        (void)purr_apply_item_headless(cfg, cfg->last_media, cfg->last_depth, kind, NULL, NULL, 0);
    }
    purr_restore_widgets();
    purr_spawn_tray();
}

/* ---------------- HTTPS fetch & SHA-256 verification ---------------- */

static size_t curl_mem_cb(void *ptr, size_t size, size_t nmemb, void *ud) {
    GByteArray *arr = (GByteArray *)ud;
    size_t total = size * nmemb;
    g_byte_array_append(arr, (const guint8 *)ptr, (guint)total);
    return total;
}

static size_t curl_file_cb(void *ptr, size_t size, size_t nmemb, void *ud) {
    return fwrite(ptr, size, nmemb, (FILE *)ud);
}

static bool url_allowed(const char *url) {
    return url && (g_str_has_prefix(url, "https://") || g_str_has_prefix(url, "http://127.0.0.1"));
}

bool purr_http_get_to_mem(const char *url, GByteArray *out, long timeout_sec, char *err, size_t err_sz) {
    if (!url_allowed(url)) {
        if (err && err_sz) g_strlcpy(err, "Only HTTPS URLs are allowed", err_sz);
        return false;
    }
    CURL *c = curl_easy_init();
    if (!c) return false;
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout_sec > 0 ? timeout_sec : 15L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "Purrallax/0.5");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, curl_mem_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    if (rc != CURLE_OK || code < 200 || code >= 300) {
        if (err && err_sz) snprintf(err, err_sz, "HTTP error (%ld): %s", code, curl_easy_strerror(rc));
        return false;
    }
    return true;
}

bool purr_sha256_file(const char *path, char out_hex[65]) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    GChecksum *cs = g_checksum_new(G_CHECKSUM_SHA256);
    guint8 buf[16384];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) g_checksum_update(cs, buf, (gssize)n);
    fclose(f);
    g_strlcpy(out_hex, g_checksum_get_string(cs), 65);
    g_checksum_free(cs);
    return true;
}

bool purr_http_get_to_file(const char *url, const char *dst_path, const char *expected_sha256,
                           long timeout_sec, char *err, size_t err_sz) {
    if (!url_allowed(url)) {
        if (err && err_sz) g_strlcpy(err, "Only HTTPS URLs are allowed", err_sz);
        return false;
    }
    char *dir = g_path_get_dirname(dst_path);
    g_mkdir_with_parents(dir, 0755);
    g_free(dir);
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", dst_path, (long)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    CURL *c = curl_easy_init();
    if (!c) { fclose(f); unlink(tmp); return false; }
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout_sec > 0 ? timeout_sec : 60L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "Purrallax/0.5");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, curl_file_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    fclose(f);
    if (rc != CURLE_OK || code < 200 || code >= 300) {
        unlink(tmp);
        if (err && err_sz) snprintf(err, err_sz, "Download failed (%ld): %s", code, curl_easy_strerror(rc));
        return false;
    }
    if (expected_sha256 && expected_sha256[0]) {
        char got[65];
        if (!purr_sha256_file(tmp, got) || g_ascii_strcasecmp(got, expected_sha256) != 0) {
            unlink(tmp);
            if (err && err_sz) g_strlcpy(err, "SHA-256 checksum mismatch", err_sz);
            return false;
        }
    }
    if (rename(tmp, dst_path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}
