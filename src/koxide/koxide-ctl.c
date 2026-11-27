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
    if (s < 0) {
        fprintf(stderr, "cannot connect to %s: %s\n", KXP_SOCK_PATH, strerror(errno));
        return 2;
    }
    int rc = 1;
    if (!strcmp(cmd, "status")) {
        if (kxp_send(s, KXP_CTL_STATUS, 1, NULL, 0, -1)) { perror("send"); close(s); return 2; }
        uint8_t type = 0; uint32_t req = 0; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
        struct pollfd pf = { s, POLLIN, 0 };
        if (poll(&pf, 1, 2000) <= 0) { fprintf(stderr, "timeout\n"); close(s); return 1; }
        if (kxp_recv(s, &type, &req, pl, &len, NULL) != 1 || type != KXP_STATE || len < 384) {
            fprintf(stderr, "bad reply (type=%u len=%u)\n", type, len);
            close(s);
            return 1;
        }
        struct kxp_status2 st; memset(&st, 0, sizeof(st));
        memcpy(&st, pl, len < sizeof(st) ? len : sizeof(st));
        int has_caps = (len >= sizeof(st));
        uint16_t ac = st.agent_count > 8 ? 8 : st.agent_count;
        uint8_t hl = st.holder_len > sizeof(st.holder) ? (uint8_t)sizeof(st.holder) : st.holder_len;

        printf("panel      : %u (%s)\n", st.panel_id, st.connected ? "connected" : "absent");
        printf("mode       : %ux%u\n", st.mode_w, st.mode_h);
        printf("connector  : %u  crtc : %u\n", st.conn_id, st.crtc_id);
        printf("lease      : %s  seq=%u\n", st.lease_active ? "active" : "free", st.lease_seq);
        printf("holder     : %.*s%s\n", hl, st.holder,
               (has_caps && hl && !(st.holder_caps & KXP_CAP_SESSION_PRESERVING)) ? " [non-preserving]" : "");
        printf("client pid : %d\n", (int)st.client_pid);
        printf("frames     : %u\n", st.frame_seq);
        printf("agents     : %u\n", ac);
        for (uint16_t i = 0; i < ac; i++) {
            uint8_t al = st.agent_len[i] > sizeof(st.agents[i]) ? (uint8_t)sizeof(st.agents[i]) : st.agent_len[i];
            const char *tag = (has_caps && !(st.agent_caps[i] & KXP_CAP_SESSION_PRESERVING)) ? " [non-preserving]" : "";
            printf("  - %.*s%s\n", al, st.agents[i], tag);
        }
        rc = 0;
    } else if (!strcmp(cmd, "switch") && argc > 2) {
        struct kxp_ctl_switch sw; memset(&sw, 0, sizeof(sw));
        kxp_setstr(&sw.name_len, sw.name, argv[2], sizeof(sw.name));
        if (kxp_send(s, KXP_CTL_SWITCH, 1, &sw, sizeof(sw), -1)) { perror("send"); close(s); return 2; }
        uint8_t t2 = 0; uint32_t r2 = 0; uint8_t p2[KXP_MAX_PAYLOAD]; uint32_t l2 = sizeof(p2);
        struct pollfd pf2 = { s, POLLIN, 0 };
        if (poll(&pf2, 1, 5000) <= 0) {
            fprintf(stderr, "switch timeout -> %s\n", argv[2]);
            rc = 1;
        } else if (kxp_recv(s, &t2, &r2, p2, &l2, NULL) != 1) {
            fprintf(stderr, "switch bad reply -> %s\n", argv[2]);
            rc = 1;
        } else if (t2 == KXP_NACK) {
            struct kxp_nack nk; memset(&nk, 0, sizeof(nk));
            memcpy(&nk, p2, l2 < sizeof(nk) ? l2 : sizeof(nk));
            uint8_t ml = nk.msg_len > sizeof(nk.msg) ? (uint8_t)sizeof(nk.msg) : nk.msg_len;
            fprintf(stderr, "switch rejected (err=%u): %.*s -> %s\n", nk.error, ml, nk.msg, argv[2]);
            rc = 1;
        } else if (t2 == KXP_ACK && l2 >= sizeof(struct kxp_ack)) {
            struct kxp_ack a2; memcpy(&a2, p2, sizeof(a2));
            if (a2.status != KXP_OK) {
                fprintf(stderr, "switch rejected (status=%u) -> %s\n", a2.status, argv[2]);
                rc = 1;
            } else {
                printf("switch requested -> %s\n", argv[2]);
                rc = 0;
            }
        } else {
            fprintf(stderr, "switch unexpected reply type=%u -> %s\n", t2, argv[2]);
            rc = 1;
        }
    } else if (!strcmp(cmd, "revoke")) {
        if (kxp_send(s, KXP_CTL_REVOKE, 1, NULL, 0, -1)) { perror("send"); close(s); return 2; }
        uint8_t t2 = 0; uint32_t r2 = 0; uint8_t p2[256]; uint32_t l2 = sizeof(p2);
        struct pollfd pf2 = { s, POLLIN, 0 };
        if (poll(&pf2, 1, 5000) > 0) (void)kxp_recv(s, &t2, &r2, p2, &l2, NULL);
        printf("revoke requested\n");
        rc = 0;
    } else {
        fprintf(stderr, "usage: koxide-ctl status|revoke|switch <agent>\n");
        rc = 2;
    }
    close(s);
    return rc;
}
