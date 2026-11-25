/* koxide-ctl — 副屏控制入口（status / revoke） */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>
#include "control_proto.h"

static const char *state_name(uint16_t s) {
    switch (s) {
    case 0: return "idle";
    case 1: return "granted";
    case 2: return "active";
    case 3: return "paused";
    default: return "?";
    }
}

int main(int argc, char **argv) {
    const char *cmd = argc > 1 ? argv[1] : "status";
    int s = kxp_connect(NULL);
    if (s < 0) { fprintf(stderr, "cannot connect to %s: %s\n", KXP_SOCK_PATH, strerror(errno)); return 2; }
    int rc = 1;
    if (!strcmp(cmd, "status")) {
        if (kxp_send(s, KXP_CTL_STATUS, 1, NULL, 0, -1)) { perror("send"); return 2; }
        uint8_t type = 0; uint32_t req = 0; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
        struct pollfd pf = { s, POLLIN, 0 };
        if (poll(&pf, 1, 2000) <= 0) { fprintf(stderr, "timeout\n"); close(s); return 1; }
        if (kxp_recv(s, &type, &req, pl, &len, NULL) != 1 || type != KXP_STATE) { fprintf(stderr, "bad reply\n"); close(s); return 1; }
        struct kxp_status *st = (void *)pl;
        printf("panel      : %u (%s)\n", st->panel_id, st->connected ? "connected" : "absent");
        printf("mode       : %ux%u\n", st->mode_w, st->mode_h);
        printf("connector  : %u  crtc : %u\n", st->conn_id, st->crtc_id);
        printf("lease      : %s  seq=%u\n", st->lease_active ? "active" : "free", st->lease_seq);
        printf("client pid : %d\n", (int)st->client_pid);
        printf("frames     : %u\n", st->frame_seq);
        rc = 0;
    } else if (!strcmp(cmd, "revoke")) {
        if (kxp_send(s, KXP_CTL_REVOKE, 1, NULL, 0, -1)) { perror("send"); return 2; }
        printf("revoke requested\n");
        rc = 0;
    } else {
        fprintf(stderr, "usage: koxide-ctl status|revoke\n");
        rc = 2;
    }
    close(s);
    return rc;
}
