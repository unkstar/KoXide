/* lease-takeover —— 在 211 里用 lease fd 直接驱动副屏，验证跨 LXC 上屏 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/mman.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

static int make_fb(int fd, int w, int h, uint32_t *out_fb, unsigned char **out_map, uint32_t *out_pitch) {
    uint32_t handle = 0, pitch = 0, fbid = 0;
    uint64_t size = 0;
    if (drmModeCreateDumbBuffer(fd, w, h, 32, 0, &handle, &pitch, &size)) return -1;
    if (drmModeAddFB(fd, w, h, 24, 32, pitch, handle, &fbid)) return -2;
    uint64_t off = 0;
    void *m = NULL;
    if (drmModeMapDumbBuffer(fd, handle, &off)) return -3;
    m = mmap(NULL, (size_t)pitch * h, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)off);
    if (m == MAP_FAILED) return -4;
    *out_fb = fbid; *out_map = m; *out_pitch = pitch;
    return 0;
}

static void paint(unsigned char *p, uint32_t pitch, int w, int h, int seq, int r, int g, int b) {
    for (int y = 0; y < h; y++) {
        unsigned char *row = p + (size_t)y * pitch;
        for (int x = 0; x < w; x++) {
            int band = ((x / 64) + (y / 64) + seq) & 1;
            unsigned char px = band ? 255 : 32;
            row[x*4+0] = band ? (unsigned char)b : 0;
            row[x*4+1] = band ? (unsigned char)g : 0;
            row[x*4+2] = band ? (unsigned char)r : 0;
            row[x*4+3] = 255;
        }
    }
    /* 顶部一条随帧号移动的黑白格，肉眼可判断翻页 */
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < w; x++) {
            int cell = ((x + seq * 40) / 32) & 1;
            unsigned char *px = p + (size_t)y * pitch + x * 4;
            px[0] = px[1] = px[2] = cell ? 255 : 0; px[3] = 255;
        }
}

int main(int argc, char **argv) {
    int seconds = (argc > 1) ? atoi(argv[1]) : 10;
    const char *path = "/opt/panel/lease.sock";
    int s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof(sa.sun_path) - 1);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect"); return 1; }

    uint32_t hdr[4] = {0};
    char cbuf[CMSG_SPACE(sizeof(int))];
    struct msghdr msg; memset(&msg, 0, sizeof(msg));
    struct iovec io = { .iov_base = hdr, .iov_len = sizeof(hdr) };
    msg.msg_iov = &io; msg.msg_iovlen = 1;
    msg.msg_control = cbuf; msg.msg_controllen = sizeof(cbuf);
    if (recvmsg(s, &msg, 0) < 0) { perror("recvmsg"); return 1; }
    int fd = -1;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm))
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS)
            memcpy(&fd, CMSG_DATA(cm), sizeof(int));
    if (fd < 0) return 2;
    printf("lease fd=%d conn=%u crtc=%u plane=%u\n", fd, hdr[0], hdr[1], hdr[2]);

    drmModeConnectorPtr conn = drmModeGetConnector(fd, hdr[0]);
    if (!conn || conn->count_modes == 0) { printf("no connector/mode\n"); return 3; }
    drmModeModeInfo mode = conn->modes[0];
    printf("mode %dx%d@%d\n", mode.hdisplay, mode.vdisplay, mode.vrefresh);

    uint32_t fb[2] = {0, 0}, pitch = 0;
    unsigned char *map[2] = {NULL, NULL};
    for (int i = 0; i < 2; i++) {
        int rc = make_fb(fd, mode.hdisplay, mode.vdisplay, &fb[i], &map[i], &pitch);
        if (rc) { printf("make_fb %d rc=%d errno=%d\n", i, rc, errno); return 4; }
    }
    printf("fb0=%u fb1=%u pitch=%u\n", fb[0], fb[1], pitch);

    paint(map[0], pitch, mode.hdisplay, mode.vdisplay, 0, 255, 40, 40);
    if (drmModeSetCrtc(fd, hdr[1], fb[0], 0, 0, &hdr[0], 1, &mode)) {
        printf("SetCrtc failed errno=%d\n", errno); return 5;
    }
    printf("SetCrtc ok — panel should show red/green checker\n");

    int front = 0;
    for (int i = 0; i < seconds * 30; i++) {
        int back = 1 - front;
        paint(map[back], pitch, mode.hdisplay, mode.vdisplay, i, 40, 120, 255);
        if (drmModePageFlip(fd, hdr[1], fb[back], 0, NULL) == 0) front = back;
        usleep(33000);
    }
    printf("flips done, exiting\n");
    close(s);
    return 0;
}
