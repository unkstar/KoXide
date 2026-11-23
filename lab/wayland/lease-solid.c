/* lease-solid —— 用 1080p 纯色测试面板链路 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/mman.h>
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

int main(int argc, char **argv) {
    int wantw = (argc > 1) ? atoi(argv[1]) : 1920;
    int wanth = (argc > 2) ? atoi(argv[2]) : 1080;
    uint32_t conn = 0, crtc = 0;
    int fd = -1;
    for (int a = 0; a < 20 && fd < 0; a++) { fd = lease_connect(&conn, &crtc); if (fd < 0) sleep(1); }
    if (fd < 0) { fprintf(stderr, "no lease\n"); return 1; }
    drmModeConnectorPtr c = drmModeGetConnector(fd, conn);
    if (!c) { fprintf(stderr, "no conn\n"); return 1; }
    drmModeModeInfo m = {0};
    for (int i = 0; i < c->count_modes; i++)
        if (c->modes[i].hdisplay == wantw && c->modes[i].vdisplay == wanth) { m = c->modes[i]; break; }
    if (!m.hdisplay) { fprintf(stderr, "mode %dx%d not found\n", wantw, wanth); return 1; }
    uint32_t handle = 0, pitch = 0, fb = 0; uint64_t size = 0;
    drmModeCreateDumbBuffer(fd, m.hdisplay, m.vdisplay, 32, 0, &handle, &pitch, &size);
    drmModeAddFB(fd, m.hdisplay, m.vdisplay, 24, 32, pitch, handle, &fb);
    uint64_t off = 0; void *map = NULL;
    drmModeMapDumbBuffer(fd, handle, &off);
    map = mmap(NULL, (size_t)pitch * m.vdisplay, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)off);
    if (map && map != MAP_FAILED) {
        for (int y = 0; y < m.vdisplay; y++) {
            unsigned char *row = (unsigned char *)map + (size_t)y * pitch;
            for (int x = 0; x < m.hdisplay; x++) { row[x*4+0] = 0; row[x*4+1] = 200; row[x*4+2] = 0; row[x*4+3] = 255; }
        }
    }
    int rc = drmModeSetCrtc(fd, crtc, fb, 0, 0, &conn, 1, &m);
    printf("set %dx%d rc=%d, holding 25s\n", m.hdisplay, m.vdisplay, rc);
    fflush(stdout);
    sleep(25);
    return 0;
}
