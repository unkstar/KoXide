/* koxide-ctl — 副屏控制入口（status / switch [--wait N] / revoke） */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <poll.h>
#include "control_proto.h"

static int query_status(struct kxp_status2 *out_st, int *out_has_caps) {
    int s = kxp_connect(NULL);
    if (s < 0) return -1;
    if (kxp_send(s, KXP_CTL_STATUS, 1, NULL, 0, -1)) { close(s); return -1; }
    uint8_t type = 0; uint32_t req = 0; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
    struct pollfd pf = { s, POLLIN, 0 };
    if (poll(&pf, 1, 2000) <= 0) { close(s); return -1; }
    if (kxp_recv(s, &type, &req, pl, &len, NULL) != 1 || type != KXP_STATE || len < 384) {
        close(s);
        return -1;
    }
    memset(out_st, 0, sizeof(*out_st));
    memcpy(out_st, pl, len < sizeof(*out_st) ? len : sizeof(*out_st));
    if (out_has_caps) *out_has_caps = (len >= sizeof(*out_st));
    close(s);
    return 0;
}

static unsigned long now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)(ts.tv_sec * 1000UL + ts.tv_nsec / 1000000UL);
}

int main(int argc, char **argv) {
    const char *cmd = argc > 1 ? argv[1] : "status";
    if (!strcmp(cmd, "status")) {
        struct kxp_status2 st; int has_caps = 0;
        if (query_status(&st, &has_caps) != 0) {
            fprintf(stderr, "cannot query %s: %s\n", KXP_SOCK_PATH, strerror(errno));
            return 2;
        }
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
            int non_pres = has_caps && !(st.agent_caps[i] & KXP_CAP_SESSION_PRESERVING);
            int inv = has_caps && (st.agent_caps[i] & KXP_CAP_INVALID);
            printf("  - %.*s%s%s\n", al, st.agents[i],
                   non_pres ? " [non-preserving]" : "",
                   inv ? " [invalid]" : "");
        }
        return 0;
    }

    int s = kxp_connect(NULL);
    if (s < 0) {
        fprintf(stderr, "cannot connect to %s: %s\n", KXP_SOCK_PATH, strerror(errno));
        return 2;
    }
    int rc = 1;
    if (!strcmp(cmd, "switch") && argc > 2) {
        const char *target = argv[2];
        int wait_sec = 0;
        for (int i = 3; i + 1 < argc; i++) {
            if (!strcmp(argv[i], "--wait")) wait_sec = atoi(argv[++i]);
        }
        struct kxp_ctl_switch sw; memset(&sw, 0, sizeof(sw));
        kxp_setstr(&sw.name_len, sw.name, target, sizeof(sw.name));
        if (kxp_send(s, KXP_CTL_SWITCH, 1, &sw, sizeof(sw), -1)) { perror("send"); close(s); return 2; }
        uint8_t t2 = 0; uint32_t r2 = 0; uint8_t p2[KXP_MAX_PAYLOAD]; uint32_t l2 = sizeof(p2);
        struct pollfd pf2 = { s, POLLIN, 0 };
        if (poll(&pf2, 1, 6000) <= 0) {
            fprintf(stderr, "switch timeout -> %s\n", target);
            rc = 1;
        } else if (kxp_recv(s, &t2, &r2, p2, &l2, NULL) != 1) {
            fprintf(stderr, "switch bad reply -> %s\n", target);
            rc = 1;
        } else if (t2 == KXP_NACK) {
            struct kxp_nack nk; memset(&nk, 0, sizeof(nk));
            memcpy(&nk, p2, l2 < sizeof(nk) ? l2 : sizeof(nk));
            uint8_t ml = nk.msg_len > sizeof(nk.msg) ? (uint8_t)sizeof(nk.msg) : nk.msg_len;
            fprintf(stderr, "switch rejected (err=%u): %.*s -> %s\n", nk.error, ml, nk.msg, target);
            rc = 1;
        } else if (t2 == KXP_ACK && l2 >= sizeof(struct kxp_ack)) {
            struct kxp_ack a2; memcpy(&a2, p2, sizeof(a2));
            if (a2.status != KXP_OK) {
                fprintf(stderr, "switch rejected (status=%u) -> %s\n", a2.status, target);
                rc = 1;
            } else {
                printf("switch requested -> %s\n", target);
                rc = 0;
            }
        } else {
            fprintf(stderr, "switch unexpected reply type=%u -> %s\n", t2, target);
            rc = 1;
        }
        close(s);
        if (rc == 0 && wait_sec > 0) {
            unsigned long deadline = now_ms() + (unsigned long)wait_sec * 1000UL;
            while (now_ms() < deadline) {
                struct kxp_status2 st; int hc = 0;
                if (query_status(&st, &hc) == 0 && st.lease_active) {
                    uint8_t hl = st.holder_len > sizeof(st.holder) ? (uint8_t)sizeof(st.holder) : st.holder_len;
                    if (hl == strlen(target) && memcmp(st.holder, target, hl) == 0) return 0;
                }
                usleep(200000);
            }
            fprintf(stderr, "switch wait timeout (%ds) -> %s\n", wait_sec, target);
            return 1;
        }
        return rc;
    } else if (!strcmp(cmd, "revoke")) {
        if (kxp_send(s, KXP_CTL_REVOKE, 1, NULL, 0, -1)) { perror("send"); close(s); return 2; }
        uint8_t t2 = 0; uint32_t r2 = 0; uint8_t p2[256]; uint32_t l2 = sizeof(p2);
        struct pollfd pf2 = { s, POLLIN, 0 };
        if (poll(&pf2, 1, 6000) > 0) (void)kxp_recv(s, &t2, &r2, p2, &l2, NULL);
        printf("revoke requested\n");
        rc = 0;
    } else {
        fprintf(stderr, "usage: koxide-ctl status|revoke|switch <agent> [--wait <sec>]\n");
        rc = 2;
    }
    close(s);
    return rc;
}
