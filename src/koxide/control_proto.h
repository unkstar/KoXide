/* koxide control protocol v1 — binary framing, little-endian */
#ifndef KOXIDE_CONTROL_PROTO_H
#define KOXIDE_CONTROL_PROTO_H

#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/un.h>

#define KXP_MAGIC        0x4B4F5850u
#define KXP_VERSION      1
#define KXP_MAX_PAYLOAD  4096
#define KXP_SOCK_PATH    "/opt/panel/lease.sock"

enum kxp_type {
    KXP_HELLO         = 0x01,
    KXP_HELLO_ACK     = 0x02,
    KXP_LEASE_REQ     = 0x10,
    KXP_LEASE_GRANT   = 0x11,
    KXP_LEASE_REVOKE  = 0x12,
    KXP_LEASE_RELEASE = 0x13,
    KXP_PAUSE_REQ     = 0x20,
    KXP_PAUSE_ACK     = 0x21,
    KXP_GRANT         = 0x22,
    KXP_RESUME        = 0x23,
    KXP_FIRST_FRAME   = 0x24,
    KXP_ACK           = 0x30,
    KXP_NACK          = 0x31,
    KXP_STATE         = 0x32,
    KXP_PING          = 0x33,
    KXP_PONG          = 0x34,
    KXP_PANEL_INFO    = 0x40,
    KXP_OSD_SHOW      = 0x41,
    KXP_CTL_REVOKE    = 0x50,
    KXP_CTL_STATUS    = 0x51,
    KXP_CTL_SWITCH    = 0x52,
    KXP_CTL_LIST      = 0x53,
};

enum kxp_err {
    KXP_OK = 0, KXP_BUSY, KXP_BAD_VERSION, KXP_UNKNOWN_TYPE, KXP_NO_SUCH_BACKEND,
    KXP_REVOKED, KXP_TIMEOUT, KXP_PANEL_GONE, KXP_KMS_BUSY, KXP_MODE_UNSUPPORTED,
    KXP_NOT_READY, KXP_INTERNAL, KXP_NO_PANEL,
};

enum kxp_pause_reason {
    KXP_PAUSE_SWITCH = 1,
    KXP_PAUSE_BG     = 2,
};

#define KXP_CAP_SESSION_PRESERVING 0x1u
#define KXP_CAP_TOUCH              0x2u
#define KXP_CAP_HOT_SWITCH         0x4u
#define KXP_CAP_DIRECT_DRM         0x8u
#define KXP_CAP_INVALID            0x80000000u

struct kxp_hdr {
    uint32_t magic;
    uint8_t  version;
    uint8_t  type;
    uint16_t flags;
    uint32_t req_id;
    uint32_t length;
} __attribute__((packed));

struct kxp_hello {
    uint16_t min_ver, max_ver;
    uint32_t caps;
    uint8_t  name_len;
    char     name[63];
} __attribute__((packed));

struct kxp_hello_ack {
    uint16_t ver;
    uint32_t caps;
    uint8_t  backend_len;
    char     backend[31];
    uint8_t  session_preserving;
} __attribute__((packed));

struct kxp_lease_req {
    uint16_t panel_id;
    uint16_t backend_id;
    uint16_t want_w, want_h;
} __attribute__((packed));

struct kxp_panel_info {
    uint16_t panel_id;
    uint16_t w, h;
    uint16_t mode_count;
    /* followed by mode_count * {u16 w, u16 h, u16 refresh} */
} __attribute__((packed));

struct kxp_lease_grant {
    uint16_t panel_id;
    uint32_t conn_id, crtc_id, plane_id;
    uint32_t lease_seq;
    uint32_t mode_index;
} __attribute__((packed));

struct kxp_pause_req {
    uint16_t panel_id;
    uint32_t timeout_ms;
    uint8_t  reason; /* enum kxp_pause_reason; 0 treated as switch if timeout_ms>0 else bg */
} __attribute__((packed));

struct kxp_pause_ack { uint16_t panel_id; uint32_t last_frame; uint8_t accepted; } __attribute__((packed));
struct kxp_revoke    { uint16_t panel_id; uint32_t reason; } __attribute__((packed));
struct kxp_ack       { uint32_t req_id; uint16_t status; } __attribute__((packed));
struct kxp_nack      { uint32_t req_id; uint16_t error; uint8_t msg_len; char msg[63]; } __attribute__((packed));
struct kxp_state     { uint32_t lease_seq; uint16_t state; uint16_t backend_id; uint32_t frame_seq; } __attribute__((packed));
struct kxp_first     { uint16_t panel_id; uint32_t lease_seq; uint32_t frame_seq; } __attribute__((packed));

struct kxp_ctl_switch {
    uint8_t name_len;
    char name[63];
} __attribute__((packed));

struct kxp_status2 {
    uint16_t panel_id;
    uint16_t connected;
    uint32_t conn_id, crtc_id;
    uint32_t mode_w, mode_h;
    uint32_t lease_active;
    uint32_t client_pid;
    uint32_t lease_seq;
    uint32_t frame_seq;
    uint16_t agent_count;
    uint8_t  holder_len;
    char     holder[63];
    uint8_t  agent_len[8];
    char     agents[8][32];
    uint32_t holder_caps;
    uint32_t agent_caps[8];
} __attribute__((packed));

struct kxp_osd       { uint16_t panel_id; uint32_t duration_ms; uint8_t text_len; char text[63]; } __attribute__((packed));

static inline int kxp_send(int fd, uint8_t type, uint32_t req_id,
                           const void *payload, uint32_t len, int pass_fd) {
    if (len > KXP_MAX_PAYLOAD || (len > 0 && !payload)) {
        errno = EMSGSIZE;
        return -1;
    }
    struct kxp_hdr h;
    h.magic = KXP_MAGIC; h.version = KXP_VERSION; h.type = type;
    h.flags = 0; h.req_id = req_id; h.length = len;
    char buf[sizeof(h) + KXP_MAX_PAYLOAD];
    memcpy(buf, &h, sizeof(h));
    if (len) memcpy(buf + sizeof(h), payload, len);
    if (pass_fd < 0) {
        ssize_t n = send(fd, buf, sizeof(h) + len, MSG_NOSIGNAL);
        return n == (ssize_t)(sizeof(h) + len) ? 0 : -1;
    }
    struct msghdr msg; memset(&msg, 0, sizeof(msg));
    struct iovec io = { .iov_base = buf, .iov_len = sizeof(h) + len };
    char cbuf[CMSG_SPACE(sizeof(int))]; memset(cbuf, 0, sizeof(cbuf));
    msg.msg_iov = &io; msg.msg_iovlen = 1;
    msg.msg_control = cbuf; msg.msg_controllen = sizeof(cbuf);
    struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
    cm->cmsg_level = SOL_SOCKET; cm->cmsg_type = SCM_RIGHTS;
    cm->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cm), &pass_fd, sizeof(int));
    ssize_t n = sendmsg(fd, &msg, MSG_NOSIGNAL);
    return n == (ssize_t)(sizeof(h) + len) ? 0 : -1;
}

/* returns 1 on message, 0 on EOF/err/protocol error, -1 on EAGAIN */
static inline int kxp_recv(int fd, uint8_t *type, uint32_t *req_id,
                           void *payload, uint32_t *len, int *recv_fd) {
    struct kxp_hdr h;
    char buf[sizeof(h) + KXP_MAX_PAYLOAD];
    struct msghdr msg; memset(&msg, 0, sizeof(msg));
    struct iovec io = { .iov_base = buf, .iov_len = sizeof(buf) };
    char cbuf[CMSG_SPACE(sizeof(int) * 4)]; memset(cbuf, 0, sizeof(cbuf));
    msg.msg_iov = &io; msg.msg_iovlen = 1;
    msg.msg_control = cbuf; msg.msg_controllen = sizeof(cbuf);
    if (recv_fd) *recv_fd = -1;
    ssize_t n = recvmsg(fd, &msg, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return -1;
        return 0;
    }
    /* Collect any passed fds immediately so nothing ever leaks on error paths */
    int got_fd = -1;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm)) {
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
            size_t data_len = cm->cmsg_len >= CMSG_LEN(0) ? (size_t)(cm->cmsg_len - CMSG_LEN(0)) : 0;
            size_t nfds = data_len / sizeof(int);
            for (size_t i = 0; i < nfds; i++) {
                int f = -1;
                memcpy(&f, (unsigned char *)CMSG_DATA(cm) + i * sizeof(int), sizeof(int));
                if (f >= 0) {
                    if (recv_fd && got_fd < 0) got_fd = f;
                    else close(f);
                }
            }
        }
    }
    if (n == 0 || (size_t)n < sizeof(h)) {
        if (got_fd >= 0) close(got_fd);
        return 0;
    }
    memcpy(&h, buf, sizeof(h));
    if (h.magic != KXP_MAGIC || h.length > KXP_MAX_PAYLOAD || (size_t)n < sizeof(h) + h.length) {
        if (got_fd >= 0) close(got_fd);
        return 0;
    }
    if (h.version != KXP_VERSION) {
        if (got_fd >= 0) close(got_fd);
        struct kxp_nack nk; memset(&nk, 0, sizeof(nk));
        nk.req_id = h.req_id; nk.error = KXP_BAD_VERSION;
        const char *m = "unsupported protocol version";
        size_t ml = strlen(m);
        if (ml > sizeof(nk.msg)) ml = sizeof(nk.msg);
        memcpy(nk.msg, m, ml); nk.msg_len = (uint8_t)ml;
        (void)kxp_send(fd, KXP_NACK, h.req_id, &nk, sizeof(nk), -1);
        return 0;
    }
    if (payload && len) {
        uint32_t l = h.length < *len ? h.length : *len;
        if (l) memcpy(payload, buf + sizeof(h), l);
        *len = l;
    }
    if (type) *type = h.type;
    if (req_id) *req_id = h.req_id;
    if (recv_fd) *recv_fd = got_fd;
    return 1;
}

static inline void kxp_setstr(uint8_t *len, char *dst, const char *src, size_t cap) {
    size_t l = src ? strlen(src) : 0;
    if (l > cap) l = cap;
    if (l) memcpy(dst, src, l);
    *len = (uint8_t)l;
}

static inline int kxp_connect(const char *path) {
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path ? path : KXP_SOCK_PATH, sizeof(sa.sun_path) - 1);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        int e = errno;
        close(s);
        errno = e;
        return -1;
    }
    return s;
}

#endif
