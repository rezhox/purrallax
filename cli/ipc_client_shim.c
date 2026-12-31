#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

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
