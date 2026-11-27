/* kx-fake-agent — 协议测试客户端：支持模拟正常源、竞争源、不回 PAUSE(F4)、不出首帧(F1b)、忽略 RESUME(F1a) */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <poll.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/un.h>
#include "control_proto.h"

static volatile sig_atomic_t g_stop = 0;
static void on_sig(int sig) { (void)sig; g_stop = 1; }

static int conn(const char *name, uint32_t caps) {
    int s = kxp_connect(NULL);
    if (s < 0) return -1;
    struct kxp_hello hi; memset(&hi, 0, sizeof(hi));
    hi.min_ver = KXP_VERSION; hi.max_ver = KXP_VERSION;
    hi.caps = caps;
    kxp_setstr(&hi.name_len, hi.name, name, sizeof(hi.name));
    if (kxp_send(s, KXP_HELLO, 1, &hi, sizeof(hi), -1)) { close(s); return -1; }
    for (int i = 0; i < 100; i++) {
        struct pollfd pf = { s, POLLIN, 0 };
        if (poll(&pf, 1, 20) > 0) {
            uint8_t t = 0; uint32_t r = 0; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
            int n = kxp_recv(s, &t, &r, pl, &len, NULL);
            if (n == 1 && t == KXP_HELLO_ACK) return s;
            if (n == 0) break;
        }
    }
    close(s);
    return -1;
}

static const char *tname(uint8_t t) {
    switch (t) {
    case KXP_HELLO_ACK: return "HELLO_ACK";
    case KXP_PANEL_INFO: return "PANEL_INFO";
    case KXP_LEASE_GRANT: return "LEASE_GRANT";
    case KXP_NACK: return "NACK";
    case KXP_PAUSE_REQ: return "PAUSE_REQ";
    case KXP_RESUME: return "RESUME";
    case KXP_LEASE_REVOKE: return "REVOKE";
    case KXP_OSD_SHOW: return "OSD_SHOW";
    case KXP_PING: return "PING";
    default: return "OTHER";
    }
}

int main(int argc, char **argv) {
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    signal(SIGPIPE, SIG_IGN);

    const char *name = "fake";
    int request = 0, ack = 0, first_frame = 0, ignore_resume = 0, secs = 30;
    uint32_t caps = KXP_CAP_SESSION_PRESERVING | KXP_CAP_HOT_SWITCH;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--name") && i + 1 < argc) name = argv[++i];
        else if (!strcmp(argv[i], "--request")) request = 1;
        else if (!strcmp(argv[i], "--ack-pause")) ack = 1;
        else if (!strcmp(argv[i], "--first-frame")) first_frame = 1;
        else if (!strcmp(argv[i], "--ignore-resume")) ignore_resume = 1;
        else if (!strcmp(argv[i], "--non-preserving")) caps = KXP_CAP_DIRECT_DRM;
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) secs = atoi(argv[++i]);
    }
    int s = conn(name, caps);
    if (s < 0) { fprintf(stderr, "%s: connect failed errno=%d\n", name, errno); return 1; }
    printf("%s: registered\n", name); fflush(stdout);
    if (request) {
        struct kxp_lease_req rq; memset(&rq, 0, sizeof(rq));
        (void)kxp_send(s, KXP_LEASE_REQ, 2, &rq, sizeof(rq), -1);
    }
    int lease_fd = -1;
    uint32_t frame_seq = 0;
    time_t end = time(NULL) + secs;
    while (!g_stop && time(NULL) < end) {
        struct pollfd pf = { s, POLLIN, 0 };
        if (poll(&pf, 1, 200) <= 0) continue;
        uint8_t t = 0; uint32_t r = 0; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
        int fd = -1;
        int n = kxp_recv(s, &t, &r, pl, &len, &fd);
        if (n < 0) { if (fd >= 0) close(fd); continue; }
        if (n == 0) { if (fd >= 0) close(fd); printf("%s: disconnected\n", name); break; }
        printf("%s: recv %s fd=%d\n", name, tname(t), fd); fflush(stdout);
        if (t == KXP_PING) {
            (void)kxp_send(s, KXP_PONG, r, NULL, 0, -1);
        } else if (t == KXP_PAUSE_REQ && ack) {
            struct kxp_pause_ack a; memset(&a, 0, sizeof(a));
            a.panel_id = 0; a.last_frame = frame_seq; a.accepted = 1;
            (void)kxp_send(s, KXP_PAUSE_ACK, r, &a, sizeof(a), -1);
        } else if (t == KXP_RESUME && request && !ignore_resume) {
            struct kxp_lease_req rq; memset(&rq, 0, sizeof(rq));
            (void)kxp_send(s, KXP_LEASE_REQ, 2, &rq, sizeof(rq), -1);
        } else if (t == KXP_LEASE_GRANT && fd >= 0) {
            if (lease_fd >= 0) close(lease_fd);
            lease_fd = fd; fd = -1;
            if (first_frame && len >= sizeof(struct kxp_lease_grant)) {
                struct kxp_lease_grant g; memcpy(&g, pl, sizeof(g));
                frame_seq++;
                struct kxp_first f; memset(&f, 0, sizeof(f));
                f.panel_id = 0; f.lease_seq = g.lease_seq; f.frame_seq = frame_seq;
                (void)kxp_send(s, KXP_FIRST_FRAME, 3, &f, sizeof(f), -1);
                printf("%s: sent FIRST_FRAME seq=%u\n", name, frame_seq); fflush(stdout);
            }
        } else if (t == KXP_LEASE_REVOKE) {
            if (lease_fd >= 0) { close(lease_fd); lease_fd = -1; }
        }
        if (fd >= 0) close(fd);
    }
    if (lease_fd >= 0) close(lease_fd);
    close(s);
    return 0;
}
