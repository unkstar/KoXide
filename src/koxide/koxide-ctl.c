/* koxide-ctl — 副屏控制入口（status / switch / revoke） */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>
#include "control_proto.h"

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
        struct kxp_status2 *st = (void *)pl;
        printf("panel      : %u (%s)\n", st->panel_id, st->connected ? "connected" : "absent");
        printf("mode       : %ux%u\n", st->mode_w, st->mode_h);
        printf("connector  : %u  crtc : %u\n", st->conn_id, st->crtc_id);
        printf("lease      : %s  seq=%u\n", st->lease_active ? "active" : "free", st->lease_seq);
        printf("holder     : %.*s\n", st->holder_len, st->holder);
        printf("client pid : %d\n", (int)st->client_pid);
        printf("frames     : %u\n", st->frame_seq);
        printf("agents     : %u\n", st->agent_count);
        for (int i = 0; i < st->agent_count; i++)
            printf("  - %.*s\n", st->agent_len[i], st->agents[i]);
        rc = 0;
    } else if (!strcmp(cmd, "switch") && argc > 2) {
        struct kxp_ctl_switch sw; memset(&sw, 0, sizeof(sw));
        size_t n = strlen(argv[2]);
        if (n > sizeof(sw.name) - 1) n = sizeof(sw.name) - 1;
        memcpy(sw.name, argv[2], n); sw.name_len = (uint8_t)n;
        if (kxp_send(s, KXP_CTL_SWITCH, 1, &sw, sizeof(sw), -1)) { perror("send"); return 2; }
        {
            uint8_t t2 = 0; uint32_t r2 = 0; uint8_t p2[KXP_MAX_PAYLOAD]; uint32_t l2 = sizeof(p2);
            struct pollfd pf2 = { s, POLLIN, 0 };
            if (poll(&pf2, 1, 2000) > 0 && kxp_recv(s, &t2, &r2, p2, &l2, NULL) == 1 && t2 == KXP_ACK) {
                struct kxp_ack *a2 = (void *)p2;
                if (a2->status != KXP_OK) { fprintf(stderr, "switch rejected -> %s\n", argv[2]); rc = 1; goto done_sw; }
            }
        }
        printf("switch requested -> %s\n", argv[2]);
        rc = 0;
done_sw:;
    } else if (!strcmp(cmd, "revoke")) {
        if (kxp_send(s, KXP_CTL_REVOKE, 1, NULL, 0, -1)) { perror("send"); return 2; }
        printf("revoke requested\n");
        rc = 0;
    } else {
        fprintf(stderr, "usage: koxide-ctl status|revoke|switch <agent>\n");
        rc = 2;
    }
    close(s);
    return rc;
}
