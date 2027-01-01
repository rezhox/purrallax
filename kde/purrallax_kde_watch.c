/* SPDX-License-Identifier: MIT
 * Lightweight event-driven KDE Plasma 6 fullscreen/covered watcher in pure C11 (sd-bus).
 * Zero Python, zero GLib/PyGObject — ~1.5 MiB RSS, ASan/LSan clean.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#define BUS_NAME "dev.purrallax.KdeWatch"
#define OBJ_PATH "/Control"

static volatile sig_atomic_t g_quit = 0;
static int g_last_fs = -1;
static int g_last_occ = -1;
static int g_last_paused = -1;

static void on_sig(int s) { (void)s; g_quit = 1; }

static bool json_bool(const char *buf, const char *key, bool fallback) {
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(buf, pat);
    if (!p) return fallback;
    p = strchr(p, ':');
    if (!p) return fallback;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "true", 4) == 0) return true;
    if (strncmp(p, "false", 5) == 0) return false;
    return fallback;
}

static void load_policies(bool *pol_fs, bool *pol_occ, bool *user_paused) {
    *pol_fs = true;
    *pol_occ = true;
    *user_paused = false;
    const char *home = getenv("HOME");
    if (!home) return;
    char path[512];
    snprintf(path, sizeof(path), "%s/.config/purrallax/config.json", home);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char buf[16384];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    *pol_fs = json_bool(buf, "pause_fullscreen", true);
    *pol_occ = json_bool(buf, "pause_covered", true);
    *user_paused = json_bool(buf, "kde_user_paused", false);
}

static void send_ipc(const char *cmd) {
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    char path[256];
    if (xdg && xdg[0]) snprintf(path, sizeof(path), "%s/purrallax.sock", xdg);
    else snprintf(path, sizeof(path), "/tmp/purrallax-%ld.sock", (long)getuid());
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(addr.sun_path)) { close(fd); return; }
    strcpy(addr.sun_path, path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
        char line[128];
        int n = snprintf(line, sizeof(line), "%s\n", cmd);
        if (n > 0) (void)write(fd, line, (size_t)n);
    }
    close(fd);
}

static void run_qdbus_quiet(char *const argv[]) {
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

static void install_kwin_script(void) {
    const char *script = "/usr/share/kwin/scripts/purrallax-pause/main.js";
    if (access(script, R_OK) != 0) script = "kde/kwin-script/purrallax-pause/main.js";
    if (access(script, R_OK) != 0) return;
    char *u[] = { "qdbus6", "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting.unloadScript", "purrallax-pause", NULL };
    char *l[] = { "qdbus6", "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting.loadScript", (char *)script, "purrallax-pause", NULL };
    char *s[] = { "qdbus6", "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting.start", NULL };
    run_qdbus_quiet(u);
    run_qdbus_quiet(l);
    run_qdbus_quiet(s);
}

static int on_set_cover(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    int fs = 0, occ = 0;
    int r = sd_bus_message_read(m, "bb", &fs, &occ);
    if (r < 0) return r;
    bool pol_fs = true, pol_occ = true, user_paused = false;
    load_policies(&pol_fs, &pol_occ, &user_paused);
    bool want_paused = user_paused || (fs && pol_fs) || (occ && pol_occ);
    if (fs != g_last_fs) {
        g_last_fs = fs;
        send_ipc(fs ? "fullscreen on" : "fullscreen off");
    }
    if (occ != g_last_occ) {
        g_last_occ = occ;
        send_ipc(occ ? "occluded on" : "occluded off");
    }
    if ((int)want_paused != g_last_paused) {
        g_last_paused = (int)want_paused;
        send_ipc(want_paused ? "pause" : "resume");
    }
    return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable g_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("SetCover", "bb", "", on_set_cover, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
};

int main(void) {
    const char *desk = getenv("XDG_CURRENT_DESKTOP");
    if (!desk || !strcasestr(desk, "kde")) return 0;

    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    signal(SIGPIPE, SIG_IGN);

    sd_bus *bus = NULL;
    sd_bus_slot *slot = NULL;
    if (sd_bus_open_user(&bus) < 0) return 1;
    if (sd_bus_add_object_vtable(bus, &slot, OBJ_PATH, BUS_NAME, g_vtable, NULL) < 0) goto out;
    if (sd_bus_request_name(bus, BUS_NAME, 0) < 0) goto out;
    install_kwin_script();

    while (!g_quit) {
        int r = sd_bus_process(bus, NULL);
        if (r < 0) break;
        if (r > 0) continue;
        r = sd_bus_wait(bus, 500000);
        if (r < 0 && r != -EINTR) break;
    }

out:
    if (slot) sd_bus_slot_unref(slot);
    if (bus) sd_bus_flush_close_unref(bus);
    return 0;
}
