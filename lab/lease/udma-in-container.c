#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <linux/udmabuf.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

int main(void) {
    size_t sz = 2048u * 1536u * 4u;
    int mfd = memfd_create("xvfbfb", MFD_ALLOW_SEALING | MFD_CLOEXEC);
    if (mfd < 0) { perror("memfd"); return 1; }
    if (ftruncate(mfd, (off_t)sz)) { perror("ftruncate"); return 1; }
    unsigned char *m = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
    if (m == MAP_FAILED) { perror("mmap"); return 1; }
    memset(m, 0x66, sz);
    if (fcntl(mfd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW)) { perror("seal"); }

    int ufd = open("/dev/udmabuf", O_RDWR);
    if (ufd < 0) { perror("open udmabuf"); return 1; }
    struct udmabuf_create req = { .memfd = (uint32_t)mfd, .flags = 0, .offset = 0, .size = sz };
    int dmabuf = ioctl(ufd, UDMABUF_CREATE, &req);
    printf("udmabuf fd=%d errno=%d\n", dmabuf, errno);
    if (dmabuf < 0) return 1;

    /* 在 211 里没有 /dev/dri，用一个 lease fd 来 import */
    int s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, "/opt/panel/lease.sock", sizeof(sa.sun_path) - 1);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect lease"); return 1; }
    if (write(s, "LEASE\n", 6) < 0) { perror("write"); return 1; }
    uint32_t hdr[4] = {0};
    char cbuf[CMSG_SPACE(sizeof(int))];
    struct msghdr msg; memset(&msg, 0, sizeof(msg));
    struct iovec io = { .iov_base = hdr, .iov_len = sizeof(hdr) };
    msg.msg_iov = &io; msg.msg_iovlen = 1;
    msg.msg_control = cbuf; msg.msg_controllen = sizeof(cbuf);
    if (recvmsg(s, &msg, 0) < 0) { perror("recvmsg"); return 1; }
    int drm = -1;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm))
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS)
            memcpy(&drm, CMSG_DATA(cm), sizeof(int));
    printf("lease fd=%d conn=%u crtc=%u\n", drm, hdr[0], hdr[1]);
    if (drm < 0) return 1;

    uint32_t handle = 0;
    int rc = drmPrimeFDToHandle(drm, dmabuf, &handle);
    printf("PrimeFDToHandle rc=%d handle=%u errno=%d\n", rc, handle, errno);
    if (rc) return 1;
    uint32_t hs[4] = {handle, 0, 0, 0}, ps[4] = {8192, 0, 0, 0}, os[4] = {0};
    uint32_t fb = 0;
    rc = drmModeAddFB2(drm, 2048, 1536, 0x34325258, hs, ps, os, &fb, 0);
    printf("AddFB2 rc=%d fb=%u errno=%d\n", rc, fb, errno);
    if (!rc) {
        drmModeConnectorPtr c = drmModeGetConnector(drm, hdr[0]);
        if (c && c->count_modes) {
            drmModeModeInfo md = c->modes[0];
            int r2 = drmModeSetCrtc(drm, hdr[1], fb, 0, 0, &hdr[0], 1, &md);
            printf("SetCrtc rc=%d errno=%d （面板应显示 0x66 灰色）\n", r2, errno);
        }
    }
    sleep(5);
    return 0;
}
