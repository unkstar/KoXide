/* kx_lease.h — 客户端侧协议 v1（连接/握手/租约/心跳/待命恢复） */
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

static int kx_bg = 0;               /* 1=后台待命，等待 RESUME 后再申请租约 */
static uint32_t kx_osd_ms = 0;      /* 最近收到的 OSD 显示时长 */
static char kx_osd_text[64] = "";   /* 最近收到的 OSD 文本 */

struct kx_lease_info {
    int drm_fd;
    uint32_t conn_id, crtc_id, plane_id, lease_seq, mode_index;
    uint16_t w, h, mode_count;
    struct { uint16_t w, h, r; } modes[16];
};

static inline void kx_send_pause_ack(int s, uint32_t req, uint32_t last_frame) {
    struct kxp_pause_ack a;
    memset(&a, 0, sizeof(a));
    a.panel_id = 0;
    a.last_frame = last_frame;
    a.accepted = 1;
    (void)kxp_send(s, KXP_PAUSE_ACK, req, &a, sizeof(a), -1);
}

static inline int kx_pause_is_switch(const uint8_t *pl, uint32_t len) {
    if (len >= sizeof(struct kxp_pause_req)) {
        const struct kxp_pause_req *pr = (const struct kxp_pause_req *)pl;
        if (pr->reason == KXP_PAUSE_SWITCH) return 1;
        if (pr->reason == KXP_PAUSE_BG) return 0;
        return pr->timeout_ms > 0;
    }
    if (len >= 6) {
        uint32_t tms = 0;
        memcpy(&tms, pl + 2, sizeof(tms));
        return tms > 0;
    }
    return 1;
}

static int kx_connect_caps(const char *name, uint32_t caps) {
    int s = kxp_connect(NULL);
    if (s < 0) {
        int e = errno;
        if (getenv("KX_VERBOSE")) fprintf(stderr, "connect %s errno=%d\n", KXP_SOCK_PATH, e);
        errno = e;
        return -1;
    }
    struct kxp_hello hi; memset(&hi, 0, sizeof(hi));
    hi.min_ver = KXP_VERSION; hi.max_ver = KXP_VERSION;
    hi.caps = caps;
    kxp_setstr(&hi.name_len, hi.name, name, sizeof(hi.name));
    if (kxp_send(s, KXP_HELLO, 1, &hi, sizeof(hi), -1)) { close(s); return -1; }
    for (int i = 0; i < 200; i++) {
        struct pollfd pf = { s, POLLIN, 0 };
        int pr = poll(&pf, 1, 10);
        if (pr > 0 && (pf.revents & (POLLIN | POLLHUP | POLLERR))) {
            uint8_t t = 0; uint32_t r = 0; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
            int n = kxp_recv(s, &t, &r, pl, &len, NULL);
            if (n == 1 && t == KXP_HELLO_ACK) { kx_bg = 0; return s; }
            if (n == 0) break;
        }
    }
    close(s);
    return -1;
}

static inline int kx_connect(const char *name) {
    return kx_connect_caps(name, KXP_CAP_SESSION_PRESERVING | KXP_CAP_TOUCH | KXP_CAP_HOT_SWITCH);
}

/* 请求租约：成功返回 0 并填充 li；被占用/后台返回 -1（errno=EAGAIN/ENODEV）；断连返回 -2 */
static int kx_lease_req(int s, struct kx_lease_info *li) {
    struct kxp_lease_req lr; memset(&lr, 0, sizeof(lr));
    if (kxp_send(s, KXP_LEASE_REQ, 2, &lr, sizeof(lr), -1)) return -2;
    for (;;) {
        struct pollfd pf = { s, POLLIN, 0 };
        int pr = poll(&pf, 1, 3000);
        if (pr < 0) { if (errno == EINTR) continue; return -2; }
        if (pr == 0) { errno = ETIMEDOUT; return -1; }
        uint8_t t = 0; uint32_t r = 0; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
        int fd = -1;
        int n = kxp_recv(s, &t, &r, pl, &len, &fd);
        if (n == 0) { if (fd >= 0) close(fd); return -2; }
        if (n < 0) { if (fd >= 0) close(fd); continue; }
        if (t == KXP_PANEL_INFO && len >= sizeof(struct kxp_panel_info)) {
            struct kxp_panel_info pi;
            memcpy(&pi, pl, sizeof(pi));
            li->w = pi.w; li->h = pi.h;
            uint16_t cnt = pi.mode_count > 16 ? 16 : pi.mode_count;
            uint16_t actual = 0;
            for (uint16_t i = 0; i < cnt; i++) {
                size_t off = sizeof(pi) + (size_t)i * 6;
                if (off + 6 > len) break;
                memcpy(&li->modes[i], pl + off, 6);
                actual++;
            }
            li->mode_count = actual;
            if (fd >= 0) close(fd);
            continue;
        }
        if (t == KXP_LEASE_GRANT && len >= sizeof(struct kxp_lease_grant) && fd >= 0) {
            struct kxp_lease_grant g;
            memcpy(&g, pl, sizeof(g));
            li->drm_fd = fd; li->conn_id = g.conn_id; li->crtc_id = g.crtc_id;
            li->plane_id = g.plane_id; li->lease_seq = g.lease_seq; li->mode_index = g.mode_index;
            kx_bg = 0;
            return 0;
        }
        if (fd >= 0) close(fd);
        if (t == KXP_PING) { (void)kxp_send(s, KXP_PONG, r, NULL, 0, -1); continue; }
        if (t == KXP_PAUSE_REQ) { kx_bg = 1; kx_send_pause_ack(s, r, 0); continue; }
        if (t == KXP_NACK) {
            uint16_t err = KXP_BUSY;
            if (len >= 6) memcpy(&err, pl + 4, sizeof(err));
            if (err == KXP_NO_PANEL) errno = ENODEV;
            else errno = EAGAIN;
            kx_bg = 1;
            return -1;
        }
        if (t == KXP_LEASE_REVOKE) { errno = ENODEV; kx_bg = 1; return -1; }
    }
}

/* 待命：阻塞等待 RESUME。返回 1=收到 RESUME，-1=连接断开，0=超时 */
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
        uint8_t t = 0; uint32_t r = 0; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
        int n = kxp_recv(s, &t, &r, pl, &len, NULL);
        if (n == 0) return -1;
        if (n < 0) continue;
        if (t == KXP_PING) { (void)kxp_send(s, KXP_PONG, r, NULL, 0, -1); }
        else if (t == KXP_RESUME) { kx_bg = 0; return 1; }
        else if (t == KXP_PAUSE_REQ) { kx_bg = 1; kx_send_pause_ack(s, r, 0); }
        else if (t == KXP_LEASE_REVOKE) { kx_bg = 1; }
    }
}

/* 处理异步消息（持屏期间调用）；返回 1=需停止输出/被撤销，-1=连接断开，0=正常 */
static int kx_poll_ex(int s, uint32_t cur_frame) {
    for (;;) {
        struct pollfd pf = { s, POLLIN, 0 };
        int pr = poll(&pf, 1, 0);
        if (pr <= 0) return 0;
        uint8_t t = 0; uint32_t r = 0; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
        int n = kxp_recv(s, &t, &r, pl, &len, NULL);
        if (n == 0) return -1;
        if (n < 0) return 0;
        if (t == KXP_PING) { (void)kxp_send(s, KXP_PONG, r, NULL, 0, -1); continue; }
        if (t == KXP_LEASE_REVOKE) { kx_bg = 1; return 1; }
        if (t == KXP_RESUME) { kx_bg = 0; continue; }
        if (t == KXP_OSD_SHOW && len >= 7) {
            struct kxp_osd o;
            memset(&o, 0, sizeof(o));
            memcpy(&o, pl, len < sizeof(o) ? len : sizeof(o));
            size_t tl = o.text_len < sizeof(kx_osd_text) - 1 ? o.text_len : sizeof(kx_osd_text) - 1;
            memcpy(kx_osd_text, o.text, tl);
            kx_osd_text[tl] = 0;
            kx_osd_ms = o.duration_ms ? o.duration_ms : 3000;
            continue;
        }
        if (t == KXP_PAUSE_REQ) {
            kx_bg = 1;
            kx_send_pause_ack(s, r, cur_frame);
            if (kx_pause_is_switch(pl, len)) return 1;
            continue;
        }
    }
}

static inline int kx_poll(int s) {
    int rc = kx_poll_ex(s, 0);
    return rc != 0 ? 1 : 0;
}

#endif
