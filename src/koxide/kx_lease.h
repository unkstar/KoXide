/* kx_lease.h — 客户端侧协议 v1（连接/握手/租约/心跳） */
#ifndef KX_LEASE_H
#define KX_LEASE_H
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

static int kx_bg = 0;
static struct kx_lease_info *kx_push_target;   /* 待接收的推送 lease */  /* 后台标志：由 kx_poll 在 PAUSE/RESUME 时维护 */

struct kx_lease_info {
    int drm_fd;
    uint32_t conn_id, crtc_id, plane_id, lease_seq;
    uint16_t w, h, mode_count;
    struct { uint16_t w, h, r; } modes[16];
};

static int kx_connect(const char *name) {
    int s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (s < 0) { if (getenv("KX_VERBOSE")) fprintf(stderr, "socket errno=%d\n", errno); return -1; }
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, KXP_SOCK_PATH, sizeof(sa.sun_path) - 1);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) { int e = errno; if (getenv("KX_VERBOSE")) fprintf(stderr, "connect %s errno=%d\n", sa.sun_path, e); errno = e; close(s); return -1; }
    struct kxp_hello hi; memset(&hi, 0, sizeof(hi));
    hi.min_ver = KXP_VERSION; hi.max_ver = KXP_VERSION;
    hi.caps = KXP_CAP_SESSION_PRESERVING;
    kxp_setstr(&hi.name_len, hi.name, name, sizeof(hi.name));
    if (kxp_send(s, KXP_HELLO, 1, &hi, sizeof(hi), -1)) { close(s); return -1; }
    for (int i = 0; i < 200; i++) {
        struct pollfd pf = { s, POLLIN, 0 };
        if (poll(&pf, 1, 10) > 0 && (pf.revents & POLLIN)) {
            uint8_t t; uint32_t r; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
            int n = kxp_recv(s, &t, &r, pl, &len, NULL);
            if (n == 1 && t == KXP_HELLO_ACK) return s;
            if (n <= 0 && i > 50) break;
        }
    }
    close(s);
    return -1;
}

/* 请求租约：成功返回 0 并填充 li；被占用返回 -1（errno=EAGAIN） */
static int kx_lease_req(int s, struct kx_lease_info *li) {
    struct kxp_lease_req lr; memset(&lr, 0, sizeof(lr));
    if (kxp_send(s, KXP_LEASE_REQ, 2, &lr, sizeof(lr), -1)) return -2;
    for (;;) {
        struct pollfd pf = { s, POLLIN, 0 };
        if (poll(&pf, 1, 3000) <= 0) return -1;
        uint8_t t; uint32_t r; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
        int fd = -1;
        int n = kxp_recv(s, &t, &r, pl, &len, &fd);
        if (n <= 0) return -1;
        if (t == KXP_PANEL_INFO) {
            struct kxp_panel_info *pi = (void *)pl;
            li->w = pi->w; li->h = pi->h; li->mode_count = pi->mode_count;
            continue;
        }
        if (t == KXP_LEASE_GRANT) {
            struct kxp_lease_grant *g = (void *)pl;
            li->drm_fd = fd; li->conn_id = g->conn_id; li->crtc_id = g->crtc_id;
            li->plane_id = g->plane_id; li->lease_seq = g->lease_seq;
            return 0;
        }
        if (t == KXP_NACK) { errno = EAGAIN; if (fd >= 0) close(fd); return -1; }
        if (t == KXP_LEASE_REVOKE) { errno = ENODEV; if (fd >= 0) close(fd); return -1; }
        if (fd >= 0) close(fd);
    }
}

/* 待命：阻塞等待 RESUME。返回 1=收到 RESUME，-1=连接断开，0=超时/其它 */
static int kx_wait_resume(int s, int timeout_ms) {
    unsigned long deadline = 0;
    if (timeout_ms > 0) {
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
        deadline = (unsigned long)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000) + (unsigned long)timeout_ms;
    }
    for (;;) {
        int wait = -1;
        if (timeout_ms > 0) {
            struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
            unsigned long now = (unsigned long)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
            if (now >= deadline) return 0;
            wait = (int)(deadline - now);
        }
        struct pollfd pf = { s, POLLIN, 0 };
        int pr = poll(&pf, 1, wait);
        if (pr < 0) { if (errno == EINTR) continue; return -1; }
        if (pr == 0) return 0;
        uint8_t t; uint32_t r; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl); int fd = -1;
        int n = kxp_recv(s, &t, &r, pl, &len, &fd);
        if (n == 0) { if (fd >= 0) close(fd); return -1; }
        if (n < 0) { if (fd >= 0) close(fd); continue; }
        if (t == KXP_LEASE_GRANT && fd >= 0 && kx_push_target) {
            struct kxp_lease_grant *g = (void *)pl;
            kx_push_target->drm_fd = fd; kx_push_target->conn_id = g->conn_id;
            kx_push_target->crtc_id = g->crtc_id; kx_push_target->plane_id = g->plane_id;
            kx_push_target->lease_seq = g->lease_seq;
            kx_push_target = NULL;
            return 2;   /* 已收到推送的租约 */
        }
        if (t == KXP_PING) { kxp_send(s, KXP_PONG, r, NULL, 0, -1); }
        else if (t == KXP_RESUME) { kx_bg = 0; return 1; }
        else if (t == KXP_PAUSE_REQ) {
            kx_bg = 1;
            struct kxp_ack a; memset(&a, 0, sizeof(a)); a.req_id = r; a.status = KXP_OK;
            kxp_send(s, KXP_PAUSE_ACK, r, &a, sizeof(a), -1);
        }
        if (fd >= 0) close(fd);
    }
}

/* 处理异步消息；返回 1 表示租约被撤销 */
static int kx_poll(int s) {
    struct pollfd pf = { s, POLLIN, 0 };
    if (poll(&pf, 1, 0) <= 0) return 0;
    uint8_t t; uint32_t r; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
    int n = kxp_recv(s, &t, &r, pl, &len, NULL);
    if (n == 0) return 1;
    if (n < 0) return 0;
    if (t == KXP_PING) { kxp_send(s, KXP_PONG, r, NULL, 0, -1); return 0; }
    if (t == KXP_LEASE_REVOKE) return 1;
    if (t == KXP_RESUME) { kx_bg = 0; return 0; }
    if (t == KXP_PAUSE_REQ) {
        kx_bg = 1;
        struct kxp_ack a; memset(&a, 0, sizeof(a)); a.req_id = r; a.status = KXP_OK;
        kxp_send(s, KXP_PAUSE_ACK, r, &a, sizeof(a), -1);
        return 0;
    }
    return 0;
}

#endif
