/* wl-present —— sway 导出 dma-buf → lease 直接扫描输出（零拷贝，带帧池） */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <stdint.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <wayland-client.h>
#include "export-dmabuf-unstable-v1-client.h"

#define POOL 3
static struct zwlr_export_dmabuf_manager_v1 *manager;
static struct wl_output *output;

struct frame_state {
    uint32_t width, height, format, mod_hi, mod_lo, n;
    int fd[4];
    uint32_t size[4], offset[4], stride[4];
    int ready;
};
static struct frame_state fs;

struct slot {
    struct zwlr_export_dmabuf_frame_v1 *fr;
    uint32_t handle, fb;
    int fd;
    int used;
};
static struct slot pool[POOL];
static int idx = 0;

static void on_frame(void *d, struct zwlr_export_dmabuf_frame_v1 *f,
                     uint32_t width, uint32_t height, uint32_t ox, uint32_t oy,
                     uint32_t bflags, uint32_t flags, uint32_t format,
                     uint32_t mh, uint32_t ml, uint32_t n) {
    (void)d; (void)f; (void)ox; (void)oy; (void)bflags; (void)flags;
    memset(&fs, 0, sizeof(fs));
    fs.width = width; fs.height = height; fs.format = format;
    fs.mod_hi = mh; fs.mod_lo = ml; fs.n = n;
}
static void on_object(void *d, struct zwlr_export_dmabuf_frame_v1 *f, uint32_t index,
                      int32_t fd, uint32_t size, uint32_t offset, uint32_t stride,
                      uint32_t plane_index) {
    (void)d; (void)f; (void)plane_index;
    if (index < 4) { fs.fd[index] = fd; fs.size[index] = size; fs.offset[index] = offset; fs.stride[index] = stride; }
    else close(fd);
}
static void on_ready(void *d, struct zwlr_export_dmabuf_frame_v1 *f, uint32_t sh, uint32_t sl, uint32_t ns) {
    (void)d; (void)f; (void)sh; (void)sl; (void)ns; fs.ready = 1;
}
static void on_cancel(void *d, struct zwlr_export_dmabuf_frame_v1 *f, uint32_t reason) {
    (void)d; (void)f; (void)reason; fs.ready = -1;
}
static const struct zwlr_export_dmabuf_frame_v1_listener frame_listener = {
    .frame = on_frame, .object = on_object, .ready = on_ready, .cancel = on_cancel,
};

static void registry_global(void *d, struct wl_registry *r, uint32_t name,
                            const char *iface, uint32_t version) {
    (void)d; (void)version;
    if (!strcmp(iface, zwlr_export_dmabuf_manager_v1_interface.name))
        manager = wl_registry_bind(r, name, &zwlr_export_dmabuf_manager_v1_interface, 1);
    else if (!strcmp(iface, wl_output_interface.name) && !output)
        output = wl_registry_bind(r, name, &wl_output_interface, 1);
}
static const struct wl_registry_listener registry_listener = { .global = registry_global };

static int lease_connect(uint32_t *conn, uint32_t *crtc) {
    int s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, "/opt/panel/lease.sock", sizeof(sa.sun_path) - 1);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) { close(s); return -1; }
    if (write(s, "LEASE\n", 6) < 0) { close(s); return -1; }
    uint32_t hdr[4] = {0};
    char cbuf[CMSG_SPACE(sizeof(int))];
    struct msghdr msg; memset(&msg, 0, sizeof(msg));
    struct iovec io = { .iov_base = hdr, .iov_len = sizeof(hdr) };
    msg.msg_iov = &io; msg.msg_iovlen = 1;
    msg.msg_control = cbuf; msg.msg_controllen = sizeof(cbuf);
    if (recvmsg(s, &msg, 0) < 0) { close(s); return -1; }
    int fd = -1;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm))
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS)
            memcpy(&fd, CMSG_DATA(cm), sizeof(int));
    if (fd < 0) { close(s); return -1; }
    *conn = hdr[0]; *crtc = hdr[1];
    return fd;
}

static int relese_and_reacquire(int *drmfd_out, uint32_t *conn, uint32_t *crtc) {
    for (int a = 0; a < 60; a++) {
        int fd = lease_connect(conn, crtc);
        if (fd >= 0) { *drmfd_out = fd; return 0; }
        sleep(1);
    }
    return -1;
}

static drmModeModeInfo pick_mode(int fd, uint32_t conn, int w, int h) {
    drmModeConnectorPtr c = drmModeGetConnector(fd, conn);
    drmModeModeInfo best = {0};
    if (c) {
        for (int i = 0; i < c->count_modes; i++) {
            if (c->modes[i].hdisplay == w && c->modes[i].vdisplay == h) { best = c->modes[i]; break; }
        }
        if (!best.hdisplay && c->count_modes) best = c->modes[0];
        drmModeFreeConnector(c);
    }
    return best;
}

static int lease_alive(int fd) {
    drmModeObjectListPtr l = drmModeGetLease(fd);
    if (!l) return 0;
    free(l);
    return 1;
}

static void slot_release(int drmfd, struct slot *s) {
    if (s->fr) { zwlr_export_dmabuf_frame_v1_destroy(s->fr); s->fr = NULL; }
    if (s->fb) { drmModeRmFB(drmfd, s->fb); s->fb = 0; }
    if (s->handle) { struct drm_gem_close gc = { .handle = s->handle }; drmIoctl(drmfd, DRM_IOCTL_GEM_CLOSE, &gc); s->handle = 0; }
    if (s->fd >= 0) { close(s->fd); s->fd = -1; }
    s->used = 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    int seconds = 86400;
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atoi(argv[++i]);
    for (int i = 0; i < POOL; i++) { pool[i].fd = -1; }

    struct wl_display *wl = wl_display_connect(NULL);
    if (!wl) { fprintf(stderr, "wayland connect failed\n"); return 1; }
    struct wl_registry *reg = wl_display_get_registry(wl);
    wl_registry_add_listener(reg, &registry_listener, NULL);
    wl_display_roundtrip(wl);
    wl_display_roundtrip(wl);
    if (!manager || !output) { fprintf(stderr, "missing manager/output\n"); return 1; }

    uint32_t conn = 0, crtc = 0;
    int drmfd = -1;
    for (int a = 0; a < 30; a++) {
        drmfd = lease_connect(&conn, &crtc);
        if (drmfd >= 0) break;
        sleep(1);
    }
    if (drmfd < 0) { fprintf(stderr, "lease unavailable\n"); return 1; }
    drmModeConnectorPtr c = drmModeGetConnector(drmfd, conn);
    if (!c || !c->count_modes) { fprintf(stderr, "no mode\n"); return 1; }
    drmModeModeInfo mode = c->modes[0];
    drmModeFreeConnector(c);
    printf("lease fd=%d crtc=%u panel=%dx%d\n", drmfd, crtc, mode.hdisplay, mode.vdisplay);

    int flips = 0, first = 1;
    time_t t0 = time(NULL);
    while (time(NULL) - t0 < seconds) {
        memset(&fs, 0, sizeof(fs));
        struct zwlr_export_dmabuf_frame_v1 *fr = zwlr_export_dmabuf_manager_v1_capture_output(manager, 0, output);
        zwlr_export_dmabuf_frame_v1_add_listener(fr, &frame_listener, NULL);
        while (fs.ready == 0) {
            if (wl_display_dispatch(wl) < 0) { fprintf(stderr, "dispatch failed\n"); return 1; }
        }
        if (fs.ready < 0 || fs.n < 1 || fs.fd[0] < 0) {
            zwlr_export_dmabuf_frame_v1_destroy(fr);
            continue;
        }

        struct slot *s = &pool[idx];
        slot_release(drmfd, s);

        uint32_t handle = 0;
        if (drmPrimeFDToHandle(drmfd, fs.fd[0], &handle)) {
            fprintf(stderr, "prime failed errno=%d\n", errno);
            zwlr_export_dmabuf_frame_v1_destroy(fr);
            close(fs.fd[0]);
            usleep(200000);
            continue;
        }
        if (fs.width != (uint32_t)mode.hdisplay || fs.height != (uint32_t)mode.vdisplay) {
            drmModeModeInfo pm = pick_mode(drmfd, conn, fs.width, fs.height);
            if (pm.hdisplay) mode = pm;
        }
        uint32_t hs[4] = {handle, 0, 0, 0}, ps[4] = {fs.stride[0], 0, 0, 0}, os[4] = {fs.offset[0], 0, 0, 0};
        uint64_t mod = ((uint64_t)fs.mod_hi << 32) | fs.mod_lo;
        uint32_t fb = 0;
        int rc;
        if (mod == 0) rc = drmModeAddFB2(drmfd, fs.width, fs.height, fs.format, hs, ps, os, &fb, 0);
        else {
            uint64_t mods[4] = {mod, 0, 0, 0};
            rc = drmModeAddFB2WithModifiers(drmfd, fs.width, fs.height, fs.format, hs, ps, os, mods, &fb, DRM_MODE_FB_MODIFIERS);
        }
        if (rc) {
            fprintf(stderr, "AddFB2 failed rc=%d fmt=0x%x %ux%u mod=0x%llx\n", rc, fs.format, fs.width, fs.height, (unsigned long long)mod);
            zwlr_export_dmabuf_frame_v1_destroy(fr);
            close(fs.fd[0]);
            usleep(500000);
            continue;
        }

        s->fr = fr; s->handle = handle; s->fb = fb; s->fd = fs.fd[0]; s->used = 1;
        int krc = 0;
        if (first) {
            /* 拔插后显示器可能需要一次完整的 disable→enable 才会重新同步 */
            drmModeSetCrtc(drmfd, crtc, 0, 0, 0, NULL, 0, NULL);
            usleep(150000);
            krc = drmModeSetCrtc(drmfd, crtc, fb, 0, 0, &conn, 1, &mode);
            if (krc == 0) { first = 0; printf("SetCrtc ok fb=%u\n", fb); }
            else printf("SetCrtc failed rc=%d errno=%d\n", krc, errno);
        } else {
            krc = drmModePageFlip(drmfd, crtc, fb, 0, NULL);
            if (krc == 0) flips++;
            else printf("PageFlip failed rc=%d errno=%d\n", krc, errno);
        }
        if (krc != 0) {
            /* 先试着重新申请租约：拿到说明旧租约已失效；拿到 BUSY 说明租约还在我们手里（CRTC 暂时无效） */
            int nfd = -1; uint32_t nc = conn, nr = crtc;
            for (int a = 0; a < 3 && nfd < 0; a++) {
                nfd = lease_connect(&nc, &nr);
                if (nfd < 0) sleep(1);
            }
            if (nfd >= 0) {
                printf("lease re-acquired fd=%d crtc=%u\n", nfd, nr);
                for (int k = 0; k < POOL; k++) { slot_release(drmfd, &pool[k]); pool[k].fr = NULL; }
                close(drmfd);
                drmfd = nfd; conn = nc; crtc = nr;
                {
                    drmModeConnectorPtr c2 = drmModeGetConnector(drmfd, conn);
                    if (c2 && c2->count_modes) mode = c2->modes[0];
                    if (c2) drmModeFreeConnector(c2);
                }
            } else {
                printf("crtc not ready (%d), retry full modeset\n", krc);
            }
            first = 1;
        }
        idx = (idx + 1) % POOL;
        usleep(300000);
    }
    printf("done flips=%d\n", flips);
    return 0;
}
