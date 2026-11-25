#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

int main(void) {
    int fd = open("/dev/dri/card1", O_RDWR);
    if (fd < 0) { perror("open"); return 1; }
    drmModeResPtr res = drmModeGetResources(fd);
    if (!res) return 1;
    uint32_t crtc = res->crtcs[res->count_crtcs - 1];
    drmModeCrtcPtr c = drmModeGetCrtc(fd, crtc);
    if (c && c->mode_valid) crtc = c->crtc_id;
    if (c) drmModeFreeCrtc(c);
    printf("crtc=%u\n", crtc);
    drmVBlank v;
    memset(&v, 0, sizeof(v));
    v.request.type = DRM_VBLANK_RELATIVE;
    v.request.sequence = 1;
    ioctl(fd, DRM_IOCTL_WAIT_VBLANK, &v);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    unsigned long start = v.reply.sequence;
    unsigned long n = 1000;
    for (unsigned long i = 0; i < n; i++) {
        memset(&v, 0, sizeof(v));
        v.request.type = DRM_VBLANK_RELATIVE;
        v.request.sequence = 1;
        ioctl(fd, DRM_IOCTL_WAIT_VBLANK, &v);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double dt = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    printf("vblanks=%lu in %.3fs -> %.3f Hz (seq %lu -> %lu)\n", n, dt, n / dt, start, v.reply.sequence);
    return 0;
}
