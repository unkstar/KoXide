#define _GNU_SOURCE
/* udmabuf-scanout —— 验证 shmem/udmabuf 缓冲能否被 i915 直接扫描输出（B 路线零拷贝前提） */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

struct udmabuf_create_local { uint32_t memfd; uint32_t flags; uint64_t offset; uint64_t size; };
#define UDMABUF_CREATE_LOCAL _IOW('u', 0x42, struct udmabuf_create_local)

static uint32_t g_conn = 0, g_crtc = 0, g_plane = 0;
static int get_lease(void) {
    int s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, "/opt/panel/lease.sock", sizeof(sa.sun_path) - 1);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect"); return -1; }
    if (write(s, "LEASE\n", 6) < 0) { perror("write"); return -1; }
    uint32_t hdr[4] = {0};
    char cbuf[CMSG_SPACE(sizeof(int))];
    struct msghdr msg; memset(&msg, 0, sizeof(msg));
    struct iovec io = { .iov_base = hdr, .iov_len = sizeof(hdr) };
    msg.msg_iov = &io; msg.msg_iovlen = 1;
    msg.msg_control = cbuf; msg.msg_controllen = sizeof(cbuf);
    if (recvmsg(s, &msg, 0) < 0) { perror("recvmsg"); return -1; }
    int fd = -1;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm))
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS)
            memcpy(&fd, CMSG_DATA(cm), sizeof(int));
    g_conn = hdr[0]; g_crtc = hdr[1]; g_plane = hdr[2];
    printf("lease fd=%d conn=%u crtc=%u plane=%u\n", fd, hdr[0], hdr[1], hdr[2]);
    return fd;
}

int main(void) {
    int drmfd = get_lease();
    if (drmfd < 0) return 1;
    drmModeConnectorPtr c = drmModeGetConnector(drmfd, g_conn);
    if (!c || c->count_modes == 0) { printf("no connector\n"); return 1; }
    drmModeModeInfo mode = c->modes[0];
    int w = mode.hdisplay, h = mode.vdisplay, stride = w * 4;
    size_t size = (size_t)stride * h;
    printf("mode %dx%d stride=%d size=%zu\n", w, h, stride, size);

    int memfd = memfd_create("xvfb-fb", 0);
    if (memfd < 0) { perror("memfd"); return 1; }
    if (ftruncate(memfd, (off_t)size) < 0) { perror("ftruncate"); return 1; }
    unsigned char *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0);
    if (map == MAP_FAILED) { perror("mmap"); return 1; }

    int ufd = open("/dev/udmabuf", O_RDWR);
    if (ufd < 0) { perror("open udmabuf"); return 1; }
    struct udmabuf_create_local req;
    memset(&req, 0, sizeof(req));
    req.memfd = (uint32_t)memfd;
    req.offset = 0;
    req.size = size;
    int dmabuf = ioctl(ufd, UDMABUF_CREATE_LOCAL, &req);
    printf("udmabuf fd=%d errno=%d\n", dmabuf, errno);
    if (dmabuf < 0) return 1;

    uint32_t handle = 0;
    int rc = drmPrimeFDToHandle(drmfd, dmabuf, &handle);
    printf("PrimeFDToHandle rc=%d handle=%u errno=%d\n", rc, handle, errno);
    if (rc != 0) return 1;

    uint32_t handles[4] = {handle, 0, 0, 0};
    uint32_t pitches[4] = {(uint32_t)stride, 0, 0, 0};
    uint32_t offsets[4] = {0, 0, 0, 0};
    uint32_t fb = 0;
    rc = drmModeAddFB2(drmfd, w, h, 0x34325258 /* XRGB8888 */, handles, pitches, offsets, &fb, 0);
    printf("AddFB2 rc=%d fb=%u errno=%d\n", rc, fb, errno);
    if (rc != 0) return 1;

    for (int y = 0; y < h; y++) {
        unsigned char *row = map + (size_t)y * stride;
        for (int x = 0; x < w; x++) {
            int band = ((x / 96) + (y / 96)) & 1;
            row[x*4+0] = band ? 0 : 255;
            row[x*4+1] = band ? 200 : 0;
            row[x*4+2] = band ? 0 : 0;
            row[x*4+3] = 255;
        }
    }
    rc = drmModeSetCrtc(drmfd, g_crtc, fb, 0, 0, &g_conn, 1, &mode);
    printf("SetCrtc rc=%d errno=%d\n", rc, errno);
    if (rc != 0) return 1;
    printf("scanout from udmabuf active, sleeping 10s\n");
    for (int i = 0; i < 10; i++) {
        unsigned char *row = map + (size_t)(h / 2) * stride;
        memset(row + (i * 200) % (w * 4), 255, 200);
        sleep(1);
    }
    return 0;
}
