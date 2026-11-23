/* link-retrain —— 通过 connector 的 link-status 属性触发重训练 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

static int lease_connect(uint32_t *conn, uint32_t *crtc) {
    int s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, "/opt/panel/lease.sock", sizeof(sa.sun_path) - 1);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) return -1;
    if (write(s, "LEASE\n", 6) < 0) return -1;
    uint32_t hdr[4] = {0};
    char cbuf[CMSG_SPACE(sizeof(int))];
    struct msghdr msg; memset(&msg, 0, sizeof(msg));
    struct iovec io = { .iov_base = hdr, .iov_len = sizeof(hdr) };
    msg.msg_iov = &io; msg.msg_iovlen = 1;
    msg.msg_control = cbuf; msg.msg_controllen = sizeof(cbuf);
    if (recvmsg(s, &msg, 0) < 0) return -1;
    int fd = -1;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm))
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS)
            memcpy(&fd, CMSG_DATA(cm), sizeof(int));
    if (fd < 0) return -1;
    *conn = hdr[0]; *crtc = hdr[1];
    return fd;
}

int main(void) {
    uint32_t conn = 0, crtc = 0;
    int fd = -1;
    for (int a = 0; a < 15 && fd < 0; a++) { fd = lease_connect(&conn, &crtc); if (fd < 0) sleep(1); }
    if (fd < 0) { fprintf(stderr, "no lease\n"); return 1; }
    drmModeObjectPropertiesPtr props = drmModeObjectGetProperties(fd, conn, DRM_MODE_OBJECT_CONNECTOR);
    if (!props) { fprintf(stderr, "no props\n"); return 1; }
    uint32_t link_id = 0;
    for (uint32_t i = 0; i < props->count_props; i++) {
        drmModePropertyPtr p = drmModeGetProperty(fd, props->props[i]);
        if (!p) continue;
        if (!strcmp(p->name, "link-status")) link_id = p->prop_id;
        printf("prop %s id=%u val=%llu\n", p->name, p->prop_id, (unsigned long long)props->prop_values[i]);
        drmModeFreeProperty(p);
    }
    if (!link_id) { fprintf(stderr, "no link-status prop\n"); return 1; }
    printf("link-status id=%u\n", link_id);
    int rc;
    rc = drmModeConnectorSetProperty(fd, conn, link_id, 1); printf("set Bad rc=%d errno=%d\n", rc, errno);
    usleep(500000);
    rc = drmModeConnectorSetProperty(fd, conn, link_id, 0); printf("set Good rc=%d errno=%d\n", rc, errno);
    sleep(2);
    return 0;
}
