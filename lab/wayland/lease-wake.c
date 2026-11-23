/* lease-wake —— 取租约后用一次模式切换唤醒显示器 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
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
    for (int a = 0; a < 20 && fd < 0; a++) { fd = lease_connect(&conn, &crtc); if (fd < 0) sleep(1); }
    if (fd < 0) { fprintf(stderr, "no lease\n"); return 1; }
    drmModeConnectorPtr c = drmModeGetConnector(fd, conn);
    if (!c || c->count_modes == 0) { fprintf(stderr, "no modes\n"); return 1; }
    printf("conn=%u crtc=%u modes=%d\n", conn, crtc, c->count_modes);
    for (int i = 0; i < c->count_modes && i < 6; i++)
        printf("  mode[%d] %dx%d@%d\n", i, c->modes[i].hdisplay, c->modes[i].vdisplay, c->modes[i].vrefresh);
    uint32_t handle = 0, pitch = 0, fb = 0; uint64_t size = 0;
    if (drmModeCreateDumbBuffer(fd, c->modes[0].hdisplay, c->modes[0].vdisplay, 32, 0, &handle, &pitch, &size)) { perror("dumb"); return 1; }
    if (drmModeAddFB(fd, c->modes[0].hdisplay, c->modes[0].vdisplay, 24, 32, pitch, handle, &fb)) { perror("addfb"); return 1; }
    drmModeModeInfo m0 = c->modes[0];
    drmModeModeInfo m1 = c->modes[0];
    for (int i = 0; i < c->count_modes; i++)
        if (c->modes[i].hdisplay != m0.hdisplay) { m1 = c->modes[i]; break; }
    printf("toggle: %dx%d -> %dx%d -> back\n", m0.hdisplay, m0.vdisplay, m1.hdisplay, m1.vdisplay);
    drmModeSetCrtc(fd, crtc, 0, 0, 0, NULL, 0, NULL); usleep(300000);
    int r1 = drmModeSetCrtc(fd, crtc, fb, 0, 0, &conn, 1, &m1); printf("set m1 rc=%d\n", r1); fflush(stdout);
    sleep(3);
    int r2 = drmModeSetCrtc(fd, crtc, fb, 0, 0, &conn, 1, &m0); printf("set m0 rc=%d\n", r2); fflush(stdout);
    sleep(3);
    return 0;
}
