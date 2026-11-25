/* kx-fake-agent — 协议测试客户端：注册/申请/应答 PAUSE，打印收到的消息 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <poll.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/un.h>
#include "control_proto.h"

static int conn(const char *name) {
    int s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (s < 0) return -1;
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, KXP_SOCK_PATH, sizeof(sa.sun_path) - 1);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) { int e = errno; close(s); errno = e; return -1; }
    struct kxp_hello hi; memset(&hi, 0, sizeof(hi)); hi.min_ver = 1; hi.max_ver = 1;
    kxp_setstr(&hi.name_len, hi.name, name, sizeof(hi.name));
    kxp_send(s, KXP_HELLO, 1, &hi, sizeof(hi), -1);
    for (int i = 0; i < 100; i++) {
        struct pollfd pf = { s, POLLIN, 0 };
        if (poll(&pf, 1, 20) > 0) {
            uint8_t t; uint32_t r; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
            int n = kxp_recv(s, &t, &r, pl, &len, NULL);
            if (n == 1 && t == KXP_HELLO_ACK) return s;
        }
    }
    close(s); return -1;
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
    case KXP_PING: return "PING";
    default: return "OTHER";
    }
}

int main(int argc, char **argv) {
    const char *name = "fake"; int request = 0, ack = 0, secs = 20;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--name") && i + 1 < argc) name = argv[++i];
        else if (!strcmp(argv[i], "--request")) request = 1;
        else if (!strcmp(argv[i], "--ack-pause")) ack = 1;
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) secs = atoi(argv[++i]);
    }
    int s = conn(name);
    if (s < 0) { fprintf(stderr, "%s: connect failed errno=%d\n", name, errno); return 1; }
    printf("%s: registered\n", name); fflush(stdout);
    if (request) { struct kxp_lease_req rq; memset(&rq, 0, sizeof(rq)); kxp_send(s, KXP_LEASE_REQ, 2, &rq, sizeof(rq), -1); }
    time_t end = time(NULL) + secs;
    while (time(NULL) < end) {
        struct pollfd pf = { s, POLLIN, 0 };
        if (poll(&pf, 1, 200) <= 0) continue;
        uint8_t t; uint32_t r; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl); int fd = -1;
        int n = kxp_recv(s, &t, &r, pl, &len, &fd);
        if (n < 0) continue;  /* EAGAIN: 没有消息，继续等 */
        if (n == 0) { printf("%s: disconnected\n", name); break; }
        printf("%s: recv %s fd=%d\n", name, tname(t), fd); fflush(stdout);
        if (t == KXP_PING) kxp_send(s, KXP_PONG, r, NULL, 0, -1);
        if (t == KXP_PAUSE_REQ && ack) { struct kxp_ack a; memset(&a, 0, sizeof(a)); a.req_id = r; a.status = KXP_OK; kxp_send(s, KXP_PAUSE_ACK, r, &a, sizeof(a), -1); }
        if (t == KXP_RESUME && request) { struct kxp_lease_req rq; memset(&rq, 0, sizeof(rq)); kxp_send(s, KXP_LEASE_REQ, 2, &rq, sizeof(rq), -1); }
        if (fd >= 0) close(fd);
    }
    close(s);
    return 0;
}
