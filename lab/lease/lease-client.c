/* lease-client —— 接收 Kodi 侧发的 DRM lease fd 并验证可用性 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

int main(void) {
    const char *path = "/opt/panel/lease.sock";
    int s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (s < 0) { perror("socket"); return 1; }
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof(sa.sun_path) - 1);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect"); return 1; }

    uint32_t hdr[4] = {0};
    char cbuf[CMSG_SPACE(sizeof(int))];
    struct msghdr msg; memset(&msg, 0, sizeof(msg));
    struct iovec io = { .iov_base = hdr, .iov_len = sizeof(hdr) };
    msg.msg_iov = &io; msg.msg_iovlen = 1;
    msg.msg_control = cbuf; msg.msg_controllen = sizeof(cbuf);
    ssize_t n = recvmsg(s, &msg, 0);
    if (n < 0) { perror("recvmsg"); return 1; }
    int fd = -1;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm))
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS)
            memcpy(&fd, CMSG_DATA(cm), sizeof(int));
    printf("recv n=%zd fd=%d conn=%u crtc=%u plane=%u lessee=%u\n",
           n, fd, hdr[0], hdr[1], hdr[2], hdr[3]);
    if (fd < 0) return 2;

    drmModeObjectListPtr ol = drmModeGetLease(fd);
    if (!ol) { printf("drmModeGetLease failed errno=%d\n", errno); return 3; }
    printf("leased objects=%u:", ol->count);
    for (uint32_t i = 0; i < ol->count; i++) printf(" %u", ol->objects[i]);
    printf("\n");

    drmModeResPtr res = drmModeGetResources(fd);
    if (!res) { printf("GetResources(lease) failed errno=%d\n", errno); }
    else {
        printf("lease res: conn=%d crtc=%d enc=%d\n", res->count_connectors, res->count_crtcs, res->count_encoders);
        for (int i = 0; i < res->count_connectors; i++) {
            drmModeConnectorPtr c = drmModeGetConnector(fd, res->connectors[i]);
            if (c) { printf("  conn %u type=%u modes=%d\n", c->connector_id, c->connector_type, c->count_modes); drmModeFreeConnector(c); }
        }
    }
    /* 尝试在 lease 上创建 dumb buffer 并 AddFB */
    uint32_t handle = 0, pitch = 0, fbid = 0;
    uint64_t size = 0;
    int rc = drmModeCreateDumbBuffer(fd, 640, 480, 32, 0, &handle, &pitch, &size);
    printf("CreateDumb rc=%d errno=%d handle=%u pitch=%u size=%llu\n", rc, errno, handle, pitch, (unsigned long long)size);
    if (rc == 0) {
        rc = drmModeAddFB(fd, 640, 480, 24, 32, pitch, handle, &fbid);
        printf("AddFB rc=%d errno=%d fbid=%u\n", rc, errno, fbid);
    }
    return 0;
}
