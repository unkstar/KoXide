/* panel-present —— B 路线呈现进程：Xvfb 画面 → lease 扫描缓冲 → 直接翻页
 * 用法: panel-present [--full] [--tile N] [--fps N]
 *   --full  每帧整帧拷贝（B-全帧）
 *   默认    分块脏区拷贝（B-脏区）
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <stdint.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <time.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

static volatile int running = 1;
static void on_sig(int s) { (void)s; running = 0; }

static int lease_connect(uint32_t *conn, uint32_t *crtc) {
    int s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, "/opt/panel/lease.sock", sizeof(sa.sun_path) - 1);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect lease"); return -1; }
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
    if (fd < 0) return -1;
    *conn = hdr[0]; *crtc = hdr[1];
    return fd;
}

int main(int argc, char **argv) {
    int full = 0, tile = 128, fps = 60;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--full")) full = 1;
        else if (!strcmp(argv[i], "--tile") && i + 1 < argc) tile = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--fps") && i + 1 < argc) fps = atoi(argv[++i]);
    }
    signal(SIGTERM, on_sig); signal(SIGINT, on_sig);

    uint32_t conn = 0, crtc = 0;
    int drmfd = lease_connect(&conn, &crtc);
    if (drmfd < 0) return 1;
    drmModeConnectorPtr c = drmModeGetConnector(drmfd, conn);
    if (!c || c->count_modes == 0) { fprintf(stderr, "no connector\n"); return 1; }
    drmModeModeInfo mode = c->modes[0];
    int w = mode.hdisplay, h = mode.vdisplay;
    drmModeFreeConnector(c);
    printf("lease fd=%d conn=%u crtc=%u mode=%dx%d full=%d tile=%d fps=%d\n",
           drmfd, conn, crtc, w, h, full, tile, fps);

    uint32_t fb[2] = {0, 0}, pitch = 0;
    unsigned char *map[2] = {NULL, NULL};
    for (int i = 0; i < 2; i++) {
        uint32_t handle = 0; uint64_t size = 0;
        if (drmModeCreateDumbBuffer(drmfd, w, h, 32, 0, &handle, &pitch, &size)) { perror("dumb"); return 1; }
        if (drmModeAddFB(drmfd, w, h, 24, 32, pitch, handle, &fb[i])) { perror("addfb"); return 1; }
        uint64_t off = 0;
        if (drmModeMapDumbBuffer(drmfd, handle, &off)) { perror("map"); return 1; }
        map[i] = mmap(NULL, (size_t)pitch * h, PROT_READ | PROT_WRITE, MAP_SHARED, drmfd, (off_t)off);
        if (map[i] == MAP_FAILED) { perror("mmap"); return 1; }
    }
    printf("buffers: fb0=%u fb1=%u pitch=%u\n", fb[0], fb[1], pitch);

    Display *d = XOpenDisplay(":99");
    if (!d) { fprintf(stderr, "no display :99\n"); return 1; }
    Window root = DefaultRootWindow(d);
    int dw = DisplayWidth(d, DefaultScreen(d)), dh = DisplayHeight(d, DefaultScreen(d));
    printf("xvfb screen %dx%d\n", dw, dh);
    if (dw != w || dh != h) { fprintf(stderr, "size mismatch\n"); return 1; }

    XShmSegmentInfo shm;
    XImage *img = XShmCreateImage(d, DefaultVisual(d, DefaultScreen(d)), 24, ZPixmap, NULL, &shm, dw, dh);
    if (!img) { fprintf(stderr, "XShmCreateImage failed\n"); return 1; }
    shm.shmid = shmget(IPC_PRIVATE, (size_t)img->bytes_per_line * img->height, IPC_CREAT | 0600);
    shm.shmaddr = img->data = shmat(shm.shmid, NULL, 0);
    shm.readOnly = False;
    if (!XShmAttach(d, &shm)) { fprintf(stderr, "XShmAttach failed\n"); return 1; }
    XSync(d, False);

    unsigned char *shadow = calloc(1, (size_t)pitch * h);
    if (!shadow) return 1;

    int front = 0;
    long flips = 0, copied = 0;
    time_t t0 = time(NULL), tprev = t0;
    while (running) {
        if (!XShmGetImage(d, root, img, 0, 0, AllPlanes)) { usleep(50000); continue; }
        int back = 1 - front;
        unsigned char *dst = map[back];
        long bytes = 0;
        if (full) {
            size_t rowsz = (size_t)w * 4;
            for (int y = 0; y < h; y++)
                memcpy(dst + (size_t)y * pitch, img->data + (size_t)y * img->bytes_per_line, rowsz);
            bytes = (long)w * h * 4;
        } else {
            for (int ty = 0; ty < h; ty += tile) {
                int th = (ty + tile <= h) ? tile : (h - ty);
                for (int tx = 0; tx < w; tx += tile) {
                    int tw = (tx + tile <= w) ? tile : (w - tx);
                    int changed = 0;
                    for (int y = ty; y < ty + th && !changed; y++) {
                        unsigned char *src = img->data + (size_t)y * img->bytes_per_line + (size_t)tx * 4;
                        unsigned char *ref = shadow + (size_t)y * pitch + (size_t)tx * 4;
                        if (memcmp(src, ref, (size_t)tw * 4)) changed = 1;
                    }
                    if (!changed) continue;
                    for (int y = ty; y < ty + th; y++) {
                        unsigned char *src = img->data + (size_t)y * img->bytes_per_line + (size_t)tx * 4;
                        unsigned char *drow = dst + (size_t)y * pitch + (size_t)tx * 4;
                        unsigned char *rrow = shadow + (size_t)y * pitch + (size_t)tx * 4;
                        memcpy(drow, src, (size_t)tw * 4);
                        memcpy(rrow, src, (size_t)tw * 4);
                    }
                    bytes += (long)tw * th * 4;
                }
            }
        }
        if (bytes > 0 || full) {
            if (drmModePageFlip(drmfd, crtc, fb[back], 0, NULL) == 0) front = back;
            flips++; copied += bytes;
        }
        time_t now = time(NULL);
        if (now - tprev >= 5) {
            printf("stats: flips=%ld copied=%ldKB fps=%.1f\n", flips, copied / 1024,
                   (double)flips / (double)(now - t0 > 0 ? now - t0 : 1));
            fflush(stdout);
            tprev = now;
        }
        usleep((useconds_t)(1000000 / (fps > 0 ? fps : 60)));
    }
    printf("exit flips=%ld copied=%ldKB\n", flips, copied / 1024);
    return 0;
}
