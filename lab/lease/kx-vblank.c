/* kx-vblank — 统计某个 CRTC 的 vblank 频率（用于测量 xorg 后端的提交节奏） */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <sys/ioctl.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

static unsigned long now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

int main(int argc, char **argv) {
    const char *dev = "/dev/dri/card1";
    unsigned crtc = 0; int secs = 6;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--device") && i + 1 < argc) dev = argv[++i];
        else if (!strcmp(argv[i], "--crtc") && i + 1 < argc) crtc = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) secs = atoi(argv[++i]);
    }
    int fd = open(dev, O_RDWR);
    if (fd < 0) { printf("open %s failed errno=%d\n", dev, errno); return 1; }
    if (!crtc) {
        drmModeResPtr res = drmModeGetResources(fd);
        if (!res) { printf("getresources failed errno=%d\n", errno); return 1; }
        if (res->count_crtcs > 0) crtc = res->crtcs[0];
        drmModeFreeResources(res);
    }
    printf("device=%s crtc=%u\n", dev, crtc); fflush(stdout);
    unsigned long t0 = now_ms(), last = t0; unsigned long wins = 0, total = 0;
    while (now_ms() - t0 < (unsigned long)secs * 1000) {
        drmVBlank vbl; memset(&vbl, 0, sizeof(vbl));
        vbl.request.type = DRM_VBLANK_RELATIVE;
        vbl.request.sequence = 1;
        vbl.request.signal = 0;
        int rc = ioctl(fd, DRM_IOCTL_WAIT_VBLANK, &vbl);
        if (rc) { printf("wait_vblank failed rc=%d errno=%d\n", rc, errno); return 1; }
        wins++; total++;
        if (now_ms() - last >= 1000) { printf("%lu Hz\n", wins); fflush(stdout); wins = 0; last += 1000; }
    }
    printf("total=%lu in %ds\n", total, secs);
    return 0;
}
