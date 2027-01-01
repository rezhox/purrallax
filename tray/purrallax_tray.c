/* SPDX-License-Identifier: MIT
 * Purrallax pure C11 system tray & process control daemon.
 * Implements org.kde.StatusNotifierItem + com.canonical.dbusmenu over libsystemd sd-bus.
 * Zero Python, zero GTK — ~2 MiB RSS, zero memory leaks (ASan/LSan clean).
 *
 * Modes:
 *   purrallax-tray             Run single-instance system tray icon
 *   purrallax-tray --stop-all  Stop all Purrallax daemons, widgets, tray, and restore bg
 *   purrallax-tray --pause     Pause all active wallpaper daemons
 *   purrallax-tray --resume    Resume all active wallpaper daemons
 *   purrallax-tray --toggle    Toggle pause/resume on all active wallpaper daemons
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <time.h>
#include <unistd.h>

#define SNI_PATH   "/StatusNotifierItem"
#define SNI_IFACE  "org.kde.StatusNotifierItem"
#define MENU_PATH  "/MenuBar"
#define MENU_IFACE "com.canonical.dbusmenu"

enum {
    ID_ROOT   = 0,
    ID_OPEN   = 1,
    ID_SEP1   = 2,
    ID_PAUSE  = 3,
    ID_EDIT   = 4,
    ID_SEP2   = 5,
    ID_QUIT   = 6,
};

static volatile sig_atomic_t g_quit = 0;
static sd_bus *g_bus = NULL;
static uint32_t g_menu_rev = 1;
static int g_lock_fd = -1;

static void on_sig(int s) { (void)s; g_quit = 1; }

static void get_runtime_dir(char *out, size_t sz) {
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    snprintf(out, sz, "%s", (xdg && xdg[0]) ? xdg : "/tmp");
}

static void get_config_path(const char *name, char *out, size_t sz) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) {
        snprintf(out, sz, "%s/purrallax/%s", xdg, name);
        return;
    }
    const char *home = getenv("HOME");
    snprintf(out, sz, "%s/.config/purrallax/%s", (home && home[0]) ? home : "/tmp", name);
}

static int sock_send(const char *path, const char *cmd, char *resp, size_t resp_sz) {
    if (resp && resp_sz > 0) resp[0] = '\0';
    if (!path || !path[0]) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct timeval tv = { .tv_sec = 0, .tv_usec = 800000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(addr.sun_path)) { close(fd); return -1; }
    strcpy(addr.sun_path, path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) { close(fd); return -1; }
    char line[256];
    int n = snprintf(line, sizeof(line), "%s\n", cmd);
    if (n <= 0 || write(fd, line, (size_t)n) < 0) { close(fd); return -1; }
    if (resp && resp_sz > 1) {
        ssize_t r = read(fd, resp, resp_sz - 1);
        if (r > 0) resp[r] = '\0';
    }
    close(fd);
    return 0;
}

static int is_wallpaper_sock(const char *fn) {
    size_t len = strlen(fn);
    if (len < 6 || strcmp(fn + len - 5, ".sock") != 0) return 0;
    return strcmp(fn, "purrallax.sock") == 0 || strncmp(fn, "purrallax-m", 11) == 0;
}

static int broadcast_wallpaper_cmd(const char *cmd) {
    char rt[256];
    get_runtime_dir(rt, sizeof(rt));
    DIR *d = opendir(rt);
    if (!d) return -1;
    int ok_any = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!is_wallpaper_sock(de->d_name)) continue;
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", rt, de->d_name);
        if (sock_send(path, cmd, NULL, 0) == 0) ok_any = 1;
    }
    closedir(d);
    return ok_any ? 0 : -1;
}

static bool is_any_paused(void) {
    char rt[256];
    get_runtime_dir(rt, sizeof(rt));
    DIR *d = opendir(rt);
    if (!d) return false;
    bool saw_live = false;
    bool any_active = false;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!is_wallpaper_sock(de->d_name)) continue;
        char path[512], resp[2048];
        snprintf(path, sizeof(path), "%s/%s", rt, de->d_name);
        if (sock_send(path, "status", resp, sizeof(resp)) != 0) continue;
        saw_live = true;
        if (strstr(resp, "worker=gpu_video") || strstr(resp, "worker=gpu_parallax"))
            any_active = true;
    }
    closedir(d);
    return saw_live && !any_active;
}

static bool get_widgets_edit_mode(void) {
    char path[512];
    get_config_path("widgets.conf", path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool edit = false;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (strncmp(p, "@edit ", 6) == 0) {
            p += 6;
            while (*p && isspace((unsigned char)*p)) p++;
            edit = (*p == '1');
            break;
        }
    }
    fclose(f);
    return edit;
}

static void set_widgets_edit_mode(bool enabled) {
    char path[512], tmp[560];
    get_config_path("widgets.conf", path, sizeof(path));
    FILE *in = fopen(path, "r");
    if (in) {
        snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
        FILE *out = fopen(tmp, "w");
        if (out) {
            bool replaced = false;
            char line[2048];
            while (fgets(line, sizeof(line), in)) {
                char *p = line;
                while (*p && isspace((unsigned char)*p)) p++;
                if (strncmp(p, "@edit ", 6) == 0) {
                    fprintf(out, "@edit %d\n", enabled ? 1 : 0);
                    replaced = true;
                } else {
                    fputs(line, out);
                }
            }
            if (!replaced) fprintf(out, "@edit %d\n", enabled ? 1 : 0);
            fclose(out);
            rename(tmp, path);
        }
        fclose(in);
    }
    char rt[256], ws[512];
    get_runtime_dir(rt, sizeof(rt));
    snprintf(ws, sizeof(ws), "%s/purrallax-widgets.sock", rt);
    (void)sock_send(ws, enabled ? "edit on" : "edit off", NULL, 0);
    g_menu_rev++;
}

static void spawn_detached_argv(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        setsid();
        pid_t p2 = fork();
        if (p2 == 0) {
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, STDIN_FILENO);
                dup2(dn, STDOUT_FILENO);
                dup2(dn, STDERR_FILENO);
                if (dn > 2) close(dn);
            }
            execvp(argv[0], argv);
            _exit(127);
        }
        _exit(0);
    }
    waitpid(pid, NULL, 0);
}

static void run_sync_quiet(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > 2) close(dn);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    int st = 0;
    waitpid(pid, &st, 0);
}

static void open_studio(void) {
    if (access("/usr/bin/purrallax", X_OK) == 0) {
        char *argv[] = { "/usr/bin/purrallax", NULL };
        spawn_detached_argv(argv);
    } else {
        char *argv[] = { "python3", "ui/linux/purrallax_ui.py", NULL };
        spawn_detached_argv(argv);
    }
}

static bool comm_is_target(const char *comm, bool stop_tray) {
    /* Linux /proc/<pid>/comm truncates names to 15 chars */
    return strcmp(comm, "purrallaxd") == 0 ||
           strcmp(comm, "purrallax-video") == 0 ||
           strncmp(comm, "purrallax-rende", 15) == 0 ||
           strncmp(comm, "purrallax-widge", 15) == 0 ||
           strcmp(comm, "purrallax-x11") == 0 ||
           strncmp(comm, "purrallax-kde-w", 15) == 0 ||
           (stop_tray && strcmp(comm, "purrallax-tray") == 0);
}

static int signal_own_procs(int sig, bool stop_tray) {
    uid_t uid = getuid();
    pid_t me = getpid();
    DIR *d = opendir("/proc");
    if (!d) return 0;
    int count = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        pid_t pid = (pid_t)atoi(de->d_name);
        if (pid <= 0 || pid == me) continue;
        char spath[64];
        snprintf(spath, sizeof(spath), "/proc/%d", (int)pid);
        struct stat st;
        if (stat(spath, &st) != 0 || st.st_uid != uid) continue;
        char cpath[80], comm[64];
        snprintf(cpath, sizeof(cpath), "/proc/%d/comm", (int)pid);
        FILE *f = fopen(cpath, "r");
        if (!f) continue;
        if (fgets(comm, sizeof(comm), f)) {
            comm[strcspn(comm, "\r\n")] = '\0';
            if (comm_is_target(comm, stop_tray)) {
                count++;
                if (sig > 0) (void)kill(pid, sig);
            }
        }
        fclose(f);
    }
    closedir(d);
    return count;
}

static void restore_original_gnome_bg(void) {
    char cfg_path[512];
    get_config_path("config.json", cfg_path, sizeof(cfg_path));
    FILE *f = fopen(cfg_path, "r");
    if (!f) return;
    char buf[16384];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    const char *obj = strstr(buf, "\"orig_background\"");
    if (!obj) return;
    const char *brace = strchr(obj, '{');
    const char *end = brace ? strchr(brace, '}') : NULL;
    if (!brace || !end) return;

    const char *keys[3][2] = {
        { "org.gnome.desktop.background|picture-uri", "picture-uri" },
        { "org.gnome.desktop.background|picture-uri-dark", "picture-uri-dark" },
        { "org.gnome.desktop.screensaver|picture-uri", "picture-uri" },
    };
    for (int i = 0; i < 3; i++) {
        const char *schema = (i < 2) ? "org.gnome.desktop.background" : "org.gnome.desktop.screensaver";
        const char *kp = strstr(brace, keys[i][0]);
        if (!kp || kp > end) continue;
        const char *colon = strchr(kp, ':');
        if (!colon || colon > end) continue;
        const char *q1 = strchr(colon, '"');
        if (!q1 || q1 > end) continue;
        q1++;
        const char *q2 = strchr(q1, '"');
        if (!q2 || q2 > end) continue;
        char val[1024];
        size_t vl = (size_t)(q2 - q1);
        if (vl >= sizeof(val)) vl = sizeof(val) - 1;
        memcpy(val, q1, vl);
        val[vl] = '\0';
        /* Strip surrounding single quotes from gsettings format */
        char *vp = val;
        if (*vp == '\'') vp++;
        size_t v2 = strlen(vp);
        if (v2 > 0 && vp[v2 - 1] == '\'') vp[v2 - 1] = '\0';
        if (vp[0]) {
            char *argv[] = { "gsettings", "set", (char *)schema, (char *)keys[i][1], vp, NULL };
            run_sync_quiet(argv);
        }
    }
    char *z1[] = { "gsettings", "set", "org.gnome.desktop.background", "picture-options", "zoom", NULL };
    char *z2[] = { "gsettings", "set", "org.gnome.desktop.screensaver", "picture-options", "zoom", NULL };
    run_sync_quiet(z1);
    run_sync_quiet(z2);
}

static void stop_all_purrallax(bool restore_bg, bool stop_tray) {
    char rt[256];
    get_runtime_dir(rt, sizeof(rt));
    (void)broadcast_wallpaper_cmd("quit");
    char ws[512];
    snprintf(ws, sizeof(ws), "%s/purrallax-widgets.sock", rt);
    (void)sock_send(ws, "quit", NULL, 0);

    for (int i = 0; i < 20; i++) {
        if (signal_own_procs(0, false) == 0) break;
        usleep(60000);
    }
    if (signal_own_procs(SIGTERM, stop_tray) > 0) {
        usleep(250000);
        (void)signal_own_procs(SIGKILL, stop_tray);
    }
    DIR *d = opendir(rt);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            size_t len = strlen(de->d_name);
            if (strncmp(de->d_name, "purrallax", 9) == 0 && len > 5 &&
                strcmp(de->d_name + len - 5, ".sock") == 0) {
                char sp[512];
                snprintf(sp, sizeof(sp), "%s/%s", rt, de->d_name);
                unlink(sp);
            }
        }
        closedir(d);
    }
    if (restore_bg) restore_original_gnome_bg();
}

/* ---------------- com.canonical.dbusmenu ---------------- */

static int append_menu_item_props(sd_bus_message *m, int32_t id) {
    bool paused = is_any_paused();
    bool edit = get_widgets_edit_mode();
    int r = sd_bus_message_open_container(m, 'a', "{sv}");
    if (r < 0) return r;
    if (id == ID_SEP1 || id == ID_SEP2) {
        r = sd_bus_message_append(m, "{sv}", "type", "s", "separator");
        if (r < 0) return r;
    } else if (id == ID_OPEN) {
        r = sd_bus_message_append(m, "{sv}", "label", "s", "Open Purrallax Studio");
        if (r < 0) return r;
    } else if (id == ID_PAUSE) {
        r = sd_bus_message_append(m, "{sv}", "label", "s", paused ? "Resume Wallpaper" : "Pause Wallpaper");
        if (r < 0) return r;
    } else if (id == ID_EDIT) {
        r = sd_bus_message_append(m, "{sv}", "label", "s", "Edit Widgets Mode");
        if (r < 0) return r;
        r = sd_bus_message_append(m, "{sv}", "toggle-type", "s", "checkmark");
        if (r < 0) return r;
        r = sd_bus_message_append(m, "{sv}", "toggle-state", "i", edit ? 1 : 0);
        if (r < 0) return r;
    } else if (id == ID_QUIT) {
        r = sd_bus_message_append(m, "{sv}", "label", "s", "Stop & Quit Purrallax");
        if (r < 0) return r;
    }
    r = sd_bus_message_append(m, "{sv}", "enabled", "b", 1);
    if (r < 0) return r;
    r = sd_bus_message_append(m, "{sv}", "visible", "b", 1);
    if (r < 0) return r;
    return sd_bus_message_close_container(m);
}

static int menu_get_layout(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    int32_t parent_id = 0, depth = 0;
    int r = sd_bus_message_read(m, "ii", &parent_id, &depth);
    if (r < 0) return r;
    (void)sd_bus_message_skip(m, "as");

    sd_bus_message *reply = NULL;
    r = sd_bus_message_new_method_return(m, &reply);
    if (r < 0) return r;
    r = sd_bus_message_append(reply, "u", g_menu_rev);
    if (r < 0) goto out;
    r = sd_bus_message_open_container(reply, 'r', "ia{sv}av");
    if (r < 0) goto out;
    r = sd_bus_message_append(reply, "i", ID_ROOT);
    if (r < 0) goto out;
    r = sd_bus_message_open_container(reply, 'a', "{sv}");
    if (r < 0) goto out;
    r = sd_bus_message_append(reply, "{sv}", "children-display", "s", "submenu");
    if (r < 0) goto out;
    r = sd_bus_message_close_container(reply);
    if (r < 0) goto out;

    r = sd_bus_message_open_container(reply, 'a', "v");
    if (r < 0) goto out;
    if (parent_id == ID_ROOT && depth != 0) {
        const int32_t ids[] = { ID_OPEN, ID_SEP1, ID_PAUSE, ID_EDIT, ID_SEP2, ID_QUIT };
        for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
            r = sd_bus_message_open_container(reply, 'v', "(ia{sv}av)");
            if (r < 0) goto out;
            r = sd_bus_message_open_container(reply, 'r', "ia{sv}av");
            if (r < 0) goto out;
            r = sd_bus_message_append(reply, "i", ids[i]);
            if (r < 0) goto out;
            r = append_menu_item_props(reply, ids[i]);
            if (r < 0) goto out;
            r = sd_bus_message_open_container(reply, 'a', "v");
            if (r < 0) goto out;
            r = sd_bus_message_close_container(reply);
            if (r < 0) goto out;
            r = sd_bus_message_close_container(reply);
            if (r < 0) goto out;
            r = sd_bus_message_close_container(reply);
            if (r < 0) goto out;
        }
    }
    r = sd_bus_message_close_container(reply);
    if (r < 0) goto out;
    r = sd_bus_message_close_container(reply);
    if (r < 0) goto out;
    r = sd_bus_send(g_bus, reply, NULL);
out:
    sd_bus_message_unref(reply);
    return r < 0 ? r : 1;
}

static int menu_get_group_props(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    sd_bus_message *reply = NULL;
    int r = sd_bus_message_new_method_return(m, &reply);
    if (r < 0) return r;
    r = sd_bus_message_open_container(reply, 'a', "(ia{sv})");
    if (r < 0) goto out;
    r = sd_bus_message_enter_container(m, 'a', "i");
    if (r < 0) goto out;
    int32_t id = 0;
    while ((r = sd_bus_message_read(m, "i", &id)) > 0) {
        if (id < ID_OPEN || id > ID_QUIT) continue;
        r = sd_bus_message_open_container(reply, 'r', "ia{sv}");
        if (r < 0) goto out;
        r = sd_bus_message_append(reply, "i", id);
        if (r < 0) goto out;
        r = append_menu_item_props(reply, id);
        if (r < 0) goto out;
        r = sd_bus_message_close_container(reply);
        if (r < 0) goto out;
    }
    r = sd_bus_message_exit_container(m);
    if (r < 0) goto out;
    r = sd_bus_message_close_container(reply);
    if (r < 0) goto out;
    r = sd_bus_send(g_bus, reply, NULL);
out:
    sd_bus_message_unref(reply);
    return r < 0 ? r : 1;
}

static int menu_about_to_show(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    int32_t id = 0;
    (void)sd_bus_message_read(m, "i", &id);
    g_menu_rev++;
    return sd_bus_reply_method_return(m, "b", 1);
}

static int menu_event(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    int32_t id = 0;
    const char *ev = NULL;
    int r = sd_bus_message_read(m, "is", &id, &ev);
    if (r < 0) return r;
    if (ev && strcmp(ev, "clicked") == 0) {
        if (id == ID_OPEN) {
            open_studio();
        } else if (id == ID_PAUSE) {
            bool paused = is_any_paused();
            (void)broadcast_wallpaper_cmd(paused ? "resume" : "pause");
            g_menu_rev++;
            sd_bus_emit_signal(g_bus, MENU_PATH, MENU_IFACE, "LayoutUpdated", "ui", g_menu_rev, ID_ROOT);
        } else if (id == ID_EDIT) {
            bool cur = get_widgets_edit_mode();
            set_widgets_edit_mode(!cur);
            sd_bus_emit_signal(g_bus, MENU_PATH, MENU_IFACE, "LayoutUpdated", "ui", g_menu_rev, ID_ROOT);
        } else if (id == ID_QUIT) {
            stop_all_purrallax(true, false);
            g_quit = 1;
        }
    }
    return sd_bus_reply_method_return(m, "");
}

static int menu_prop_version(sd_bus *b, const char *p, const char *i, const char *pr,
                             sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)b; (void)p; (void)i; (void)pr; (void)ud; (void)err;
    return sd_bus_message_append(reply, "u", 3);
}

static int menu_prop_status(sd_bus *b, const char *p, const char *i, const char *pr,
                            sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)b; (void)p; (void)i; (void)pr; (void)ud; (void)err;
    return sd_bus_message_append(reply, "s", "normal");
}

static const sd_bus_vtable g_menu_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Version", "u", menu_prop_version, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", menu_prop_status, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_METHOD("GetLayout", "iias", "u(ia{sv}av)", menu_get_layout, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetGroupProperties", "aias", "a(ia{sv})", menu_get_group_props, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AboutToShow", "i", "b", menu_about_to_show, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Event", "isvu", "", menu_event, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("LayoutUpdated", "ui", 0),
    SD_BUS_VTABLE_END
};

/* ---------------- org.kde.StatusNotifierItem ---------------- */

static int sni_activate(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    open_studio();
    return sd_bus_reply_method_return(m, "");
}

static int sni_secondary_activate(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    bool paused = is_any_paused();
    (void)broadcast_wallpaper_cmd(paused ? "resume" : "pause");
    g_menu_rev++;
    sd_bus_emit_signal(g_bus, MENU_PATH, MENU_IFACE, "LayoutUpdated", "ui", g_menu_rev, ID_ROOT);
    return sd_bus_reply_method_return(m, "");
}

static int sni_noop(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    return sd_bus_reply_method_return(m, "");
}

static int sni_prop_menu(sd_bus *b, const char *p, const char *i, const char *pr,
                         sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)b; (void)p; (void)i; (void)pr; (void)ud; (void)err;
    return sd_bus_message_append(reply, "o", MENU_PATH);
}

static int sni_prop_bool_true(sd_bus *b, const char *p, const char *i, const char *pr,
                              sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)b; (void)p; (void)i; (void)pr; (void)ud; (void)err;
    return sd_bus_message_append(reply, "b", 1);
}

static int sni_prop_u32_zero(sd_bus *b, const char *p, const char *i, const char *pr,
                             sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)b; (void)p; (void)i; (void)pr; (void)ud; (void)err;
    return sd_bus_message_append(reply, "u", 0);
}

static int sni_prop_empty_pixmap(sd_bus *b, const char *p, const char *i, const char *pr,
                                 sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)b; (void)p; (void)i; (void)pr; (void)ud; (void)err;
    int r = sd_bus_message_open_container(reply, 'a', "(iiay)");
    if (r < 0) return r;
    return sd_bus_message_close_container(reply);
}

static int sni_prop_tooltip(sd_bus *b, const char *p, const char *i, const char *pr,
                            sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)b; (void)p; (void)i; (void)pr; (void)ud; (void)err;
    int r = sd_bus_message_open_container(reply, 'r', "sa(iiay)ss");
    if (r < 0) return r;
    r = sd_bus_message_append(reply, "s", "dev.purrallax.studio");
    if (r < 0) return r;
    r = sd_bus_message_open_container(reply, 'a', "(iiay)");
    if (r < 0) return r;
    r = sd_bus_message_close_container(reply);
    if (r < 0) return r;
    r = sd_bus_message_append(reply, "ss", "Purrallax", "Live Wallpaper Studio");
    if (r < 0) return r;
    return sd_bus_message_close_container(reply);
}

static int sni_prop_router(sd_bus *b, const char *p, const char *i, const char *pr,
                           sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)b; (void)p; (void)i; (void)ud; (void)err;
    if (strcmp(pr, "Category") == 0) return sd_bus_message_append(reply, "s", "ApplicationStatus");
    if (strcmp(pr, "Id") == 0) return sd_bus_message_append(reply, "s", "purrallax-tray");
    if (strcmp(pr, "Title") == 0) return sd_bus_message_append(reply, "s", "Purrallax");
    if (strcmp(pr, "Status") == 0) return sd_bus_message_append(reply, "s", "Active");
    if (strcmp(pr, "IconName") == 0) return sd_bus_message_append(reply, "s", "dev.purrallax.studio");
    return sd_bus_message_append(reply, "s", "");
}

static const sd_bus_vtable g_sni_vtable_routed[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Category", "s", sni_prop_router, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Id", "s", sni_prop_router, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Title", "s", sni_prop_router, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", sni_prop_router, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("WindowId", "u", sni_prop_u32_zero, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconName", "s", sni_prop_router, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("IconPixmap", "a(iiay)", sni_prop_empty_pixmap, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("OverlayIconName", "s", sni_prop_router, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AttentionIconName", "s", sni_prop_router, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ToolTip", "(sa(iiay)ss)", sni_prop_tooltip, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ItemIsMenu", "b", sni_prop_bool_true, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Menu", "o", sni_prop_menu, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_METHOD("Activate", "ii", "", sni_activate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SecondaryActivate", "ii", "", sni_secondary_activate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ContextMenu", "ii", "", sni_noop, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Scroll", "is", "", sni_noop, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
};

static int register_sni(const char *bus_name) {
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_call_method(
        g_bus,
        "org.kde.StatusNotifierWatcher",
        "/StatusNotifierWatcher",
        "org.kde.StatusNotifierWatcher",
        "RegisterStatusNotifierItem",
        &err, NULL, "s", bus_name);
    sd_bus_error_free(&err);
    return r;
}

static int on_watcher_owner_changed(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    const char *name = NULL, *old_o = NULL, *new_o = NULL;
    if (sd_bus_message_read(m, "sss", &name, &old_o, &new_o) >= 0 &&
        name && strcmp(name, "org.kde.StatusNotifierWatcher") == 0 && new_o && new_o[0]) {
        (void)register_sni((const char *)ud);
    }
    return 0;
}

static int acquire_lock(void) {
    char rt[256], lock_path[512];
    get_runtime_dir(rt, sizeof(rt));
    snprintf(lock_path, sizeof(lock_path), "%s/purrallax-tray.lock", rt);
    g_lock_fd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (g_lock_fd < 0) return -1;
    if (flock(g_lock_fd, LOCK_EX | LOCK_NB) != 0) {
        close(g_lock_fd);
        g_lock_fd = -1;
        return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1) {
        if (strcmp(argv[1], "--stop-all") == 0) {
            stop_all_purrallax(true, true);
            return 0;
        }
        if (strcmp(argv[1], "--pause") == 0)
            return broadcast_wallpaper_cmd("pause") == 0 ? 0 : 1;
        if (strcmp(argv[1], "--resume") == 0)
            return broadcast_wallpaper_cmd("resume") == 0 ? 0 : 1;
        if (strcmp(argv[1], "--toggle") == 0) {
            bool paused = is_any_paused();
            return broadcast_wallpaper_cmd(paused ? "resume" : "pause") == 0 ? 0 : 1;
        }
    }

    int lk = acquire_lock();
    if (lk == 1) return 0; /* already running */
    if (lk < 0) return 1;

    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    signal(SIGPIPE, SIG_IGN);

    sd_bus_slot *sni_slot = NULL, *menu_slot = NULL, *watch_slot = NULL;
    char bus_name[128] = "";
    int r = sd_bus_open_user(&g_bus);
    if (r < 0) goto cleanup;

    snprintf(bus_name, sizeof(bus_name), "org.kde.StatusNotifierItem-%ld-1", (long)getpid());

    r = sd_bus_add_object_vtable(g_bus, &sni_slot, SNI_PATH, SNI_IFACE, g_sni_vtable_routed, NULL);
    if (r < 0) goto cleanup;
    r = sd_bus_add_object_vtable(g_bus, &menu_slot, MENU_PATH, MENU_IFACE, g_menu_vtable, NULL);
    if (r < 0) goto cleanup;
    r = sd_bus_request_name(g_bus, bus_name, 0);
    if (r < 0) goto cleanup;
    (void)sd_bus_match_signal(
        g_bus, &watch_slot,
        "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameOwnerChanged",
        on_watcher_owner_changed, bus_name);
    (void)register_sni(bus_name);

    malloc_trim(0);

    while (!g_quit) {
        r = sd_bus_process(g_bus, NULL);
        if (r < 0) break;
        if (r > 0) continue;
        r = sd_bus_wait(g_bus, 500000);
        if (r < 0 && r != -EINTR) break;
    }

cleanup:
    if (watch_slot) sd_bus_slot_unref(watch_slot);
    if (menu_slot) sd_bus_slot_unref(menu_slot);
    if (sni_slot) sd_bus_slot_unref(sni_slot);
    if (g_bus) sd_bus_flush_close_unref(g_bus);
    if (g_lock_fd >= 0) {
        flock(g_lock_fd, LOCK_UN);
        close(g_lock_fd);
    }
    return 0;
}
