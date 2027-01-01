/* SPDX-License-Identifier: MIT */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern int32_t purr_ipc_client_send(const uint8_t *cmd, uint64_t cmd_len, uint8_t *resp, uint64_t resp_cap);

int main(int argc, char **argv) {
    if (argc < 2) {
        fputs("usage: purrctl <status|set|config|policy|pointer|fullscreen|occluded|lock|battery|idle|quit> [args...]\n", stdout);
        return 1;
    }
    uint8_t cmd[2048];
    size_t pos = 0;
    for (int i = 1; i < argc && pos + 2 < sizeof(cmd); i++) {
        if (i > 1) cmd[pos++] = ' ';
        size_t n = strlen(argv[i]);
        if (n >= sizeof(cmd) - pos - 2) n = sizeof(cmd) - pos - 2;
        memcpy(cmd + pos, argv[i], n);
        pos += n;
    }
    cmd[pos++] = '\n';

    uint8_t resp[4096];
    int32_t n = purr_ipc_client_send(cmd, (uint64_t)pos, resp, sizeof(resp) - 1);
    if (n < 0) {
        fprintf(stdout, "purrctl: daemon unreachable (rc=%d)\n", n);
        return 1;
    }
    resp[n] = '\0';
    fputs((const char *)resp, stdout);
    return 0;
}
