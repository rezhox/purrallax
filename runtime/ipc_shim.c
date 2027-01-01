#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_listen_fd = -1;
static int g_client_fd = -1;
static pid_t g_worker_pid = -1;
static int g_worker_stdin = -1;
static char g_sock_path[256];
static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_child_exited = 0;

void purr_ipc_stop_worker(void);

static void handle_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static void handle_sigchld(int sig) {
    (void)sig;
    g_child_exited = 1;
}

static void resolve_socket_path(char *out, size_t cap) {
    const char *env_sock = getenv("PURR_SOCK");
    if (env_sock && env_sock[0] != '\0') {
        snprintf(out, cap, "%s", env_sock);
        return;
    }
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    if (xdg && xdg[0] != '\0') {
        snprintf(out, cap, "%s/purrallax.sock", xdg);
    } else {
        snprintf(out, cap, "/tmp/purrallax-%ld.sock", (long)getuid());
    }
}

static int resolve_config_path(const char *name, char *dir_out, size_t dir_cap, char *file_out, size_t file_cap) {
    if (!name || name[0] == '\0' || strchr(name, '/') || strstr(name, "..")) return -1;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0] != '\0') {
        snprintf(dir_out, dir_cap, "%s/purrallax", xdg);
    } else {
        const char *home = getenv("HOME");
        if (!home || home[0] == '\0') return -2;
        snprintf(dir_out, dir_cap, "%s/.config/purrallax", home);
    }
    snprintf(file_out, file_cap, "%s/%s", dir_out, name);
    return 0;
}

static int mkdir_p(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    size_t len = strlen(tmp);
    if (len == 0) return -1;
    if (tmp[len - 1] == '/') tmp[len - 1] = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

int32_t purr_ipc_write_config(const char *name, const uint8_t *buf, uint64_t len) {
    char dir[512], path[640], tmp[680];
    if (resolve_config_path(name, dir, sizeof(dir), path, sizeof(path)) != 0) return -1;
    if (mkdir_p(dir) != 0) return -2;
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -3;
    size_t sent = 0;
    while (sent < (size_t)len) {
        ssize_t n = write(fd, buf + sent, (size_t)len - sent);
        if (n <= 0) {
            close(fd);
            unlink(tmp);
            return -4;
        }
        sent += (size_t)n;
    }
    close(fd);
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -5;
    }
    return 0;
}

int32_t purr_ipc_read_config(const char *name, uint8_t *buf, uint64_t cap) {
    char dir[512], path[640];
    if (resolve_config_path(name, dir, sizeof(dir), path, sizeof(path)) != 0) return -1;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -2;
    ssize_t n = read(fd, buf, (size_t)(cap > 0 ? cap - 1 : 0));
    close(fd);
    if (n < 0) return -3;
    buf[n] = '\0';
    return (int32_t)n;
}

int32_t purr_ipc_listen(void) {
    signal(SIGINT, handle_sig);
    signal(SIGTERM, handle_sig);
    signal(SIGCHLD, handle_sigchld);
    signal(SIGPIPE, SIG_IGN);

    resolve_socket_path(g_sock_path, sizeof(g_sock_path));
    unlink(g_sock_path);

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(g_sock_path) >= sizeof(addr.sun_path)) {
        close(fd);
        return -2;
    }
    strcpy(addr.sun_path, g_sock_path);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -3;
    }
    if (listen(fd, 8) < 0) {
        close(fd);
        unlink(g_sock_path);
        return -4;
    }
    g_listen_fd = fd;
    return 0;
}

int32_t purr_ipc_wait_cmd(uint8_t *buf, uint64_t cap, int32_t timeout_ms) {
    if (g_stop) return -2;
    if (g_listen_fd < 0) return -1;

    // Reap exited worker cleanly immediately (including on SIGCHLD wake).
    if (g_worker_pid > 0 || g_child_exited) {
        g_child_exited = 0;
        if (g_worker_pid > 0) {
            int status = 0;
            pid_t r = waitpid(g_worker_pid, &status, WNOHANG);
            if (r == g_worker_pid) {
                g_worker_pid = -1;
                if (g_worker_stdin >= 0) {
                    close(g_worker_stdin);
                    g_worker_stdin = -1;
                }
            }
        }
    }

    struct pollfd pfd;
    pfd.fd = g_listen_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    int pr = poll(&pfd, 1, timeout_ms);
    if (g_stop) return -2;
    if (pr == 0) return 0; // timeout (idle sleep)
    if (pr < 0) {
        if (errno == EINTR) return 0;
        return -1;
    }

    int cfd = accept(g_listen_fd, NULL, NULL);
    if (cfd < 0) return 0;
    g_client_fd = cfd;

    ssize_t n = read(cfd, buf, (size_t)(cap > 0 ? cap - 1 : 0));
    if (n <= 0) {
        close(cfd);
        g_client_fd = -1;
        return 0;
    }
    buf[n] = '\0';
    return (int32_t)n;
}

int32_t purr_ipc_reply(const uint8_t *buf, uint64_t len) {
    if (g_client_fd < 0) return -1;
    size_t sent = 0;
    while (sent < (size_t)len) {
        ssize_t n = write(g_client_fd, buf + sent, (size_t)len - sent);
        if (n <= 0) break;
        sent += (size_t)n;
    }
    close(g_client_fd);
    g_client_fd = -1;
    return 0;
}

int32_t purr_ipc_spawn_worker(
    const char *bin_path,
    const char *mode,
    const char *media_path,
    const char *depth_path,
    uint32_t max_fps,
    uint32_t depth_pct,
    uint32_t speed_pct,
    uint32_t fit_mode
) {
    // Reap any exited/defunct worker immediately before deciding whether to reuse.
    if (g_worker_pid > 0) {
        int st = 0;
        if (waitpid(g_worker_pid, &st, WNOHANG) == g_worker_pid) {
            g_worker_pid = -1;
            if (g_worker_stdin >= 0) {
                close(g_worker_stdin);
                g_worker_stdin = -1;
            }
        } else {
            // Stop previous worker cleanly so switching Video A -> Video B always restarts with new media!
            purr_ipc_stop_worker();
        }
    }
    int pipe_fds[2];
    if (pipe(pipe_fds) < 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return -2;
    }
    if (pid == 0) {
        dup2(pipe_fds[0], STDIN_FILENO);
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        char fps_buf[16], d_buf[16], s_buf[16], f_buf[16];
        snprintf(fps_buf, sizeof(fps_buf), "%u", max_fps);
        snprintf(d_buf, sizeof(d_buf), "%u", depth_pct);
        snprintf(s_buf, sizeof(s_buf), "%u", speed_pct);
        snprintf(f_buf, sizeof(f_buf), "%u", fit_mode);
        const char *hl = getenv("PURR_HEADLESS");
        // For video mode on Wayland (non-headless), prefer Zero-EGL `purrallax-video`
        // beside `purrallax-render` (drops 45.9 MB libLLVM.so tax), falling back cleanly.
        if (strcmp(mode, "video") == 0 && !(hl && strcmp(hl, "1") == 0)) {
            char zero_bin[512];
            strncpy(zero_bin, bin_path, sizeof(zero_bin) - 1);
            zero_bin[sizeof(zero_bin) - 1] = '\0';
            char *slash = strrchr(zero_bin, '/');
            if (slash) {
                snprintf(slash + 1, sizeof(zero_bin) - (size_t)(slash + 1 - zero_bin), "purrallax-video");
            } else {
                snprintf(zero_bin, sizeof(zero_bin), "./purrallax-video");
            }
            if (access(zero_bin, X_OK) == 0) {
                execl(zero_bin, zero_bin, media_path, fps_buf, (char *)NULL);
            }
        }
        char mode_buf[64];
        if (hl && strcmp(hl, "1") == 0) {
            snprintf(mode_buf, sizeof(mode_buf), "%s-headless", mode);
        } else {
            snprintf(mode_buf, sizeof(mode_buf), "%s", mode);
        }
        execl(bin_path, bin_path, mode_buf, media_path, depth_path, fps_buf, d_buf, s_buf, f_buf, (char *)NULL);
        _exit(127);
    }
    close(pipe_fds[0]);
    g_worker_stdin = pipe_fds[1];
    g_worker_pid = pid;
    return (int32_t)pid;
}

int32_t purr_ipc_send_worker(const uint8_t *buf, uint64_t len) {
    if (g_worker_stdin < 0 || g_worker_pid <= 0) return -1;
    ssize_t n = write(g_worker_stdin, buf, (size_t)len);
    return n > 0 ? (int32_t)n : -1;
}

static void resolve_runtime_file(const char *name, char *out, size_t cap) {
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    if (xdg && xdg[0] != '\0') {
        snprintf(out, cap, "%s/%s", xdg, name);
    } else {
        snprintf(out, cap, "/tmp/%s-%ld", name, (long)getuid());
    }
}

static void resolve_per_output_file(const char *stem, const char *ext, char *out, size_t cap) {
    char name[160];
    const char *conn = getenv("PURR_CONNECTOR");
    const char *mon = getenv("PURR_MONITOR");
    if (conn && conn[0] != '\0') {
        snprintf(name, sizeof(name), "%s-%s%s", stem, conn, ext);
    } else if (mon && mon[0] != '\0') {
        snprintf(name, sizeof(name), "%s-m%s%s", stem, mon, ext);
    } else {
        snprintf(name, sizeof(name), "%s%s", stem, ext);
    }
    resolve_runtime_file(name, out, cap);
}

void purr_ipc_clear_resume(void) {
    char p[512];
    resolve_per_output_file("purrallax-resume", ".state", p, sizeof(p));
    unlink(p);
    resolve_per_output_file("purrallax-paused", ".ppm", p, sizeof(p));
    unlink(p);
}

int32_t purr_shm_commit_ppm(const char *ppm_path);

int32_t purr_ipc_shm_commit_best(const char *fallback_ppm) {
    char paused[512];
    resolve_per_output_file("purrallax-paused", ".ppm", paused, sizeof(paused));
    struct stat st;
    if (stat(paused, &st) == 0 && st.st_size > 16) {
        if (purr_shm_commit_ppm(paused) == 0) return 0;
    }
    if (fallback_ppm && fallback_ppm[0] != '\0') {
        return purr_shm_commit_ppm(fallback_ppm);
    }
    return -1;
}

void purr_ipc_stop_worker(void) {
    if (g_worker_stdin >= 0) {
        const char *q = "quit\n";
        (void)write(g_worker_stdin, q, 5);
        close(g_worker_stdin);
        g_worker_stdin = -1;
    }
    if (g_worker_pid > 0) {
        int status = 0;
        for (int i = 0; i < 60; i++) {
            if (waitpid(g_worker_pid, &status, WNOHANG) == g_worker_pid) {
                g_worker_pid = -1;
                return;
            }
            usleep(10000);
        }
        kill(g_worker_pid, SIGTERM);
        waitpid(g_worker_pid, &status, 0);
        g_worker_pid = -1;
    }
}

int32_t purr_ipc_worker_pid(void) {
    return (int32_t)g_worker_pid;
}

void purr_ipc_close(void) {
    purr_ipc_stop_worker();
    if (g_client_fd >= 0) {
        close(g_client_fd);
        g_client_fd = -1;
    }
    if (g_listen_fd >= 0) {
        close(g_listen_fd);
        g_listen_fd = -1;
    }
    if (g_sock_path[0] != '\0') {
        unlink(g_sock_path);
        g_sock_path[0] = '\0';
    }
}

int32_t purr_ipc_client_send(const uint8_t *cmd, uint64_t cmd_len, uint8_t *resp, uint64_t resp_cap) {
    char path[256];
    resolve_socket_path(path, sizeof(path));
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(addr.sun_path)) {
        close(fd);
        return -2;
    }
    strcpy(addr.sun_path, path);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -3;
    }
    if (write(fd, cmd, (size_t)cmd_len) < 0) {
        close(fd);
        return -4;
    }
    ssize_t n = read(fd, resp, (size_t)(resp_cap > 0 ? resp_cap - 1 : 0));
    close(fd);
    if (n < 0) return -5;
    resp[n] = '\0';
    return (int32_t)n;
}
