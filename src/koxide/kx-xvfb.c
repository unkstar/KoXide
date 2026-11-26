/* kx-xvfb — xvfb+pipe 后端：Xvfb 画面经共享内存取帧，拷贝到 DMA 缓冲后翻页上屏 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <errno.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/Xdamage.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include "kx_lease.h"
#include "koxide_text.h"
#include <gbm.h>

static int g_log = 2;
static void kxlog(int lvl, const char *fmt, ...) {
    if (lvl > g_log) return;
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc(10, stderr);
}

static unsigned long now_us(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)(ts.tv_sec * 1000000UL + ts.tv_nsec / 1000);
}

static unsigned long now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static void draw_osd(uint8_t *buf, uint32_t w, uint32_t h, uint32_t pitch, const char *text, int scale) {
    int tw = kx_text_width(text, scale), th = 7 * scale;
    int pad = scale * 3;
    int box_w = tw + pad * 2, box_h = th + pad * 2;
    int x0 = (int)w - box_w - 32, y0 = 32;
    for (int y = 0; y < box_h; y++) {
        int yy = y0 + y; if (yy < 0 || yy >= (int)h) continue;
        uint8_t *row = buf + (size_t)yy * pitch;
        for (int x = 0; x < box_w; x++) {
            int xx = x0 + x; if (xx < 0 || xx >= (int)w) continue;
            uint8_t *q = row + (size_t)xx * 4;
            q[0] = (uint8_t)(q[0] * 0.15); q[1] = (uint8_t)(q[1] * 0.15); q[2] = (uint8_t)(q[2] * 0.15);
        }
    }
    int cx = x0 + pad, cy = y0 + pad;
    for (const char *p = text; *p; p++) {
        int idx = kx_font_index(*p);
        for (int row = 0; row < 7; row++) {
            unsigned char bits = kx_font[idx][row];
            for (int col = 0; col < 5; col++) {
                if (!(bits & (0x10 >> col))) continue;
                for (int sy = 0; sy < scale; sy++)
                    for (int sx = 0; sx < scale; sx++) {
                        int x = cx + col * scale + sx, y = cy + row * scale + sy;
                        if (x < 0 || y < 0 || x >= (int)w || y >= (int)h) continue;
                        uint8_t *q = buf + (size_t)y * pitch + (size_t)x * 4;
                        q[0] = 255; q[1] = 255; q[2] = 255;
                    }
            }
        }
        cx += 6 * scale;
    }
}

struct buf { uint32_t handle, fb, pitch; uint64_t size; uint8_t *map; struct gbm_bo *bo; };

static int make_buf_gbm(struct gbm_device *gbm, int drmfd, uint32_t w, uint32_t h, struct buf *b) {
    b->bo = gbm_bo_create(gbm, w, h, GBM_FORMAT_XRGB8888, GBM_BO_USE_LINEAR | GBM_BO_USE_RENDERING);
    if (!b->bo) { kxlog(0, "gbm_bo_create failed"); return -1; }
    b->pitch = gbm_bo_get_stride(b->bo);
    int fd = gbm_bo_get_fd(b->bo);
    if (fd < 0) { kxlog(0, "gbm_bo_get_fd failed"); return -1; }
    if (drmPrimeFDToHandle(drmfd, fd, &b->handle)) { kxlog(0, "PrimeFDToHandle failed errno=%d", errno); close(fd); return -1; }
    uint32_t hs[4] = { b->handle, 0, 0, 0 }, ps[4] = { b->pitch, 0, 0, 0 }, os[4] = { 0, 0, 0, 0 };
    uint64_t mod = gbm_bo_get_modifier(b->bo);
    int rc;
    if (mod == 0 || mod == 0xffffffffffffffffULL) rc = drmModeAddFB2(drmfd, w, h, GBM_FORMAT_XRGB8888, hs, ps, os, &b->fb, 0);
    else { uint64_t mods[4] = { mod, 0, 0, 0 }; rc = drmModeAddFB2WithModifiers(drmfd, w, h, GBM_FORMAT_XRGB8888, hs, ps, os, mods, &b->fb, DRM_MODE_FB_MODIFIERS); }
    close(fd);
    if (rc) { kxlog(0, "AddFB2 failed rc=%d errno=%d", rc, errno); return -1; }
    void *map = NULL; uint32_t stride = 0;
    void *ptr = gbm_bo_map(b->bo, 0, 0, w, h, GBM_BO_TRANSFER_WRITE, &stride, &map);
    if (!ptr) { kxlog(0, "gbm_bo_map failed"); return -1; }
    kxlog(2, "gbm buf: fd=%d handle=%u fb=%u pitch=%u stride=%u", fd, b->handle, b->fb, b->pitch, stride);
    b->map = (uint8_t *)ptr;
    b->size = (uint64_t)stride * h;
    if (stride == 0 || b->size > (uint64_t)w * h * 8) { kxlog(0, "bad gbm stride=%u size=%llu", stride, (unsigned long long)b->size); return -1; }
    memset(b->map, 0, b->size);
    return 0;
}

static int make_buf(int drmfd, uint32_t w, uint32_t h, struct buf *b) {
    uint64_t size = 0;
    if (drmModeCreateDumbBuffer(drmfd, w, h, 32, 0, &b->handle, &b->pitch, &size)) return -1;
    if (drmModeAddFB(drmfd, w, h, 24, 32, b->pitch, b->handle, &b->fb)) return -1;
    uint64_t off = 0;
    if (drmModeMapDumbBuffer(drmfd, b->handle, &off)) return -1;
    b->map = mmap(NULL, (size_t)b->pitch * h, PROT_READ | PROT_WRITE, MAP_SHARED, drmfd, (off_t)off);
    if (b->map == MAP_FAILED) return -1;
    b->size = size;
    memset(b->map, 0, (size_t)b->pitch * h);
    return 0;
}

static int wait_flip(int drmfd, int leasesock, int timeout_ms) {
    drmEventContext ev; memset(&ev, 0, sizeof(ev)); ev.version = DRM_EVENT_CONTEXT_VERSION;
    unsigned long t0 = now_ms();
    for (;;) {
        if (kx_poll(leasesock)) return -1;
        struct pollfd pf = { drmfd, POLLIN, 0 };
        int pr = poll(&pf, 1, 20);
        if (pr > 0 && (pf.revents & POLLIN)) {
            if (drmHandleEvent(drmfd, &ev) != 0) return -1;
            return 0;
        }
        if (now_ms() - t0 > (unsigned long)timeout_ms) return -2;
    }
}

int main(int argc, char **argv) {
    const char *disp = ":99";
    int fps = 30;
    int use_dma = 0;
    int no_shm = 0;
    const char *aname = "xvfb-pipe";
    const char *fbdir = NULL;
    for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "--name")) aname = argv[i + 1];
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--display") && i + 1 < argc) disp = argv[++i];
        else if (!strcmp(argv[i], "--fps") && i + 1 < argc) fps = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--fbdir") && i + 1 < argc) fbdir = argv[++i];
        else if (!strcmp(argv[i], "--dma")) use_dma = 1;
        else if (!strcmp(argv[i], "--no-shm")) no_shm = 1;
        else if (!strcmp(argv[i], "--log-level") && i + 1 < argc) g_log = atoi(argv[++i]);
    }

    Display *dpy = XOpenDisplay(disp);
    if (!dpy) { kxlog(0, "cannot open display %s", disp); return 1; }
    int scr = DefaultScreen(dpy);
    Window root = RootWindow(dpy, scr);
    XWindowAttributes wa;
    XGetWindowAttributes(dpy, root, &wa);
    kxlog(2, "x11 root %dx%d", wa.width, wa.height);

    int s = -1;
    for (;;) {
        kxlog(3, "connect: trying");
        s = kx_connect(aname);
        if (s >= 0) break;
        kxlog(2, "connect failed errno=%d", errno);
        sleep(1);
    }
    kxlog(2, "connected fd=%d", s);
    struct kx_lease_info li; memset(&li, 0, sizeof(li)); li.drm_fd = -1;
  retry_lease:
    for (;;) {
        kxlog(3, "lease: requesting");
        kx_push_target = &li;
        int lr = kx_lease_req(s, &li);
        if (lr == 0) { kx_push_target = NULL; break; }
        if (lr == -2) { kx_push_target = NULL; close(s); s = kx_connect(aname); if (s < 0) sleep(1); continue; }
        kxlog(2, "lease failed errno=%d (standby: 等 RESUME 再申请)", errno);
        int wr = kx_wait_resume(s, 30000);
        kx_push_target = NULL;
        if (wr == 2) break;                 /* 垫片已把租约推过来 */
        if (wr < 0) { close(s); s = kx_connect(aname); if (s < 0) sleep(1); }
        if (kx_poll(s)) { /* 撤销：保持同一连接，继续申请，避免从注册表消失 */ }
    }
    kxlog(2, "lease crtc=%u %ux%u seq=%u", li.crtc_id, li.w, li.h, li.lease_seq);

    uint32_t w = li.w, h = li.h;
    XImage *img = NULL;
    XShmSegmentInfo shm;
    memset(&shm, 0, sizeof(shm));
    img = NULL;
    if (!no_shm) {
        img = XShmCreateImage(dpy, DefaultVisual(dpy, scr), (unsigned)DefaultDepth(dpy, scr),
                              ZPixmap, NULL, &shm, w, h);
        if (!img) {
            kxlog(0, "XShmCreateImage failed -> fallback to XGetImage");
            no_shm = 1;
        } else {
            shm.shmid = shmget(IPC_PRIVATE, (size_t)img->bytes_per_line * img->height, IPC_CREAT | 0600);
            if (shm.shmid < 0) {
                kxlog(0, "shmget failed errno=%d -> fallback", errno);
                no_shm = 1; img = NULL;
            } else {
                img->data = (char *)shmat(shm.shmid, NULL, 0);
                if (img->data == (char *)-1) {
                    kxlog(0, "shmat failed errno=%d -> fallback", errno);
                    img->data = NULL; no_shm = 1; img = NULL;
                } else {
                    shm.shmaddr = img->data; shm.readOnly = False;
                    if (!XShmAttach(dpy, &shm)) {
                        kxlog(0, "XShmAttach failed -> fallback");
                        no_shm = 1; img = NULL;
                    } else {
                        XSync(dpy, False);
                        kxlog(2, "XShm ready: %dx%d bpl=%d", img->width, img->height, img->bytes_per_line);
                    }
                }
            }
        }
    }

    kxlog(2, "step: alloc bufs");
    struct buf bufs[2];
    struct gbm_device *gbm = NULL;
    if (use_dma) {
        int rfd = open("/dev/dri/card1", O_RDWR);
    if (rfd < 0) { kxlog(0, "card1 open failed, falling back to renderD128"); rfd = open("/dev/dri/renderD128", O_RDWR); }
        if (rfd < 0) { kxlog(0, "open renderD128 failed errno=%d", errno); return 1; }
        gbm = gbm_create_device(rfd);
        if (!gbm) { kxlog(0, "gbm_create_device failed"); return 1; }
        kxlog(2, "dma mode: gbm on renderD128");
    }
    for (int i = 0; i < 2; i++) {
        int rc = use_dma ? make_buf_gbm(gbm, li.drm_fd, w, h, &bufs[i]) : make_buf(li.drm_fd, w, h, &bufs[i]);
        if (rc) { kxlog(0, "buffer %d creation failed (dma=%d)", i, use_dma); return 1; }
        if (rc) { kxlog(0, "buffer alloc failed (dma=%d)", use_dma); return 1; }
    }

    drmModeModeInfo mode; memset(&mode, 0, sizeof(mode));
    {
        drmModeResPtr res = drmModeGetResources(li.drm_fd);
        if (!res) { kxlog(0, "drmModeGetResources failed errno=%d", errno); return 1; }
        for (int i = 0; i < res->count_connectors && !mode.hdisplay; i++) {
            drmModeConnectorPtr c = drmModeGetConnector(li.drm_fd, res->connectors[i]);
            if (!c) continue;
            if (c->connector_id == li.conn_id && c->count_modes) {
                for (int k = 0; k < c->count_modes; k++)
                    if (c->modes[k].hdisplay == w && c->modes[k].vdisplay == h) { mode = c->modes[k]; break; }
                if (!mode.hdisplay) mode = c->modes[0];
            }
            drmModeFreeConnector(c);
        }
        drmModeFreeResources(res);
    }
    if (!mode.hdisplay) { kxlog(0, "no matching mode for %ux%u", w, h); return 1; }
    kxlog(2, "mode %ux%u clock=%u", mode.hdisplay, mode.vdisplay, mode.clock);

    int cur = 0;
    if (no_shm) {
        XImage *im0 = XGetImage(dpy, root, 0, 0, (unsigned)w, (unsigned)h, AllPlanes, ZPixmap);
        if (!im0) kxlog(0, "XGetImage failed");
        if (im0 && bufs[cur].map) {
            size_t bytes = (size_t)w * 4;
            if (bytes > (size_t)im0->bytes_per_line) bytes = (size_t)im0->bytes_per_line;
            if (bytes > bufs[cur].pitch) bytes = bufs[cur].pitch;
            int rows = (int)h; if (im0->height < rows) rows = im0->height;
            for (int y = 0; y < rows; y++) memcpy(bufs[cur].map + (size_t)y * bufs[cur].pitch, im0->data + (size_t)y * im0->bytes_per_line, bytes);
            kxlog(2, "first frame copied bytes=%zu", bytes);
        }
        if (im0) XDestroyImage(im0);
        kxlog(2, "step: image freed");
    } else {
        XShmGetImage(dpy, root, img, 0, 0, AllPlanes);
        if (img && bufs[cur].map) {
            for (int y = 0; y < (int)h; y++)
                memcpy(bufs[cur].map + (size_t)y * bufs[cur].pitch, img->data + (size_t)y * img->bytes_per_line, (size_t)w * 4);
        }
    }
    if (0) draw_osd(bufs[cur].map, w, h, bufs[cur].pitch, "INPUT: XVFB", 3);
    kxlog(2, "step: setcrtc");
    if (drmModeSetCrtc(li.drm_fd, li.crtc_id, bufs[cur].fb, 0, 0, &li.conn_id, 1, &mode)) {
        kxlog(0, "SetCrtc failed errno=%d (释放后重新申请)", errno);
        close(li.drm_fd); li.drm_fd = -1;
        goto retry_lease;
    }
    kxlog(2, "SetCrtc ok fb=%u", bufs[cur].fb);
    {
        struct kxp_first f; f.lease_seq = li.lease_seq; f.frame_seq = 1;
        kxp_send(s, KXP_FIRST_FRAME, 3, &f, sizeof(f), -1);
    }
    int dmg_ev = 0, dmg_err = 0;
    Damage dmg = 0;
    int have_dmg = XDamageQueryExtension(dpy, &dmg_ev, &dmg_err);
    if (have_dmg) {
        dmg = XDamageCreate(dpy, root, XDamageReportNonEmpty);
        XSync(dpy, False);
        kxlog(2, "XDamage enabled (event=%d)", dmg_ev);
    } else {
        kxlog(0, "XDamage unavailable, capturing every frame");
    }
    int force_capture = 1;

    int fb_fd = -1; size_t fb_off = 0;
    uint8_t *stage_buf = NULL;
    if (fbdir && use_dma) stage_buf = malloc((size_t)w * h * 4);
    if (fbdir) {
        char path[256];
        snprintf(path, sizeof(path), "%s/Xvfb_screen0", fbdir);
        int ffd = open(path, O_RDONLY);
        struct stat st;
        if (ffd >= 0 && fstat(ffd, &st) == 0) {
            size_t need = (size_t)w * h * 4;
            /* 解析 XWD 头：header_size + ncolors*12 即为像素起点，bpl 来自头部 */
            uint8_t hdr[100];
            if (pread(ffd, hdr, sizeof(hdr), 0) == (ssize_t)sizeof(hdr)) {
                uint32_t header_size = 0, ncolors = 0;
                memcpy(&header_size, hdr + 0, 4);
                memcpy(&ncolors, hdr + 76, 4);
                size_t off = (size_t)header_size + (size_t)ncolors * 12;
                if (off >= 100 && off + need <= (size_t)st.st_size) fb_off = off;
            }
            if (!fb_off && (size_t)st.st_size >= need) fb_off = (size_t)st.st_size - need;  /* 回退：按文件大小推算 */
            if ((size_t)st.st_size >= need && fb_off) {
                fb_fd = ffd;
                kxlog(2, "fbdir capture(pre): %s size=%zu off=%zu", path, (size_t)st.st_size, fb_off);
            } else kxlog(0, "fbdir file too small: %zu < %zu", (size_t)st.st_size, need);
        } else kxlog(0, "fbdir open failed: %s errno=%d", path, errno);
        if (ffd >= 0 && fb_fd < 0) close(ffd);
    }

    unsigned long osd_until = now_ms() + 3000;
    int osd_drawn = 1;

    unsigned long long frames = 0;
    unsigned long t0 = now_ms();
    for (;;) {
        if (kx_poll(s)) {
            kxlog(1, "lease revoked (保持连接，回待命)");
            close(li.drm_fd); li.drm_fd = -1;
            goto retry_lease;
        }
        static unsigned long c_ok, c_ebusy, c_fail, c_timeout, c_setcrtc, t_report;
        unsigned long t_frame_us = now_us();
        unsigned long u0 = t_frame_us;
        int next = (cur + 1) % 2;
        int dx0 = 0, dy0 = 0, dx1 = w, dy1 = h;
        if (have_dmg && !force_capture) {
            XSync(dpy, False);
            int got_dmg = 0;
            dx0 = w; dy0 = h; dx1 = 0; dy1 = 0;
            while (XPending(dpy)) {
                XEvent ev; XNextEvent(dpy, &ev);
                if (ev.type == dmg_ev + XDamageNotify) {
                    XDamageNotifyEvent *de = (XDamageNotifyEvent *)&ev;
                    int ax0 = de->area.x, ay0 = de->area.y;
                    int ax1 = ax0 + de->area.width, ay1 = ay0 + de->area.height;
                    if (ax0 < 0) ax0 = 0; if (ay0 < 0) ay0 = 0;
                    if (ax1 > w) ax1 = w; if (ay1 > h) ay1 = h;
                    if (ax0 < dx0) dx0 = ax0; if (ay0 < dy0) dy0 = ay0;
                    if (ax1 > dx1) dx1 = ax1; if (ay1 > dy1) dy1 = ay1;
                    got_dmg = 1;
                }
            }
            if (got_dmg) XDamageSubtract(dpy, dmg, None, None);
            if (!got_dmg) { usleep(3000); continue; }
        }
        force_capture = 0;
        if (fb_fd >= 0 && stage_buf && use_dma && bufs[next].bo) {
            size_t n_all = (size_t)h * w * 4;
            if (pread(fb_fd, stage_buf, n_all, (off_t)fb_off) == (ssize_t)n_all)
                gbm_bo_write(bufs[next].bo, stage_buf, n_all);
        } else if (fb_fd >= 0 && stage_buf) {
            size_t rowbytes = (size_t)w * 4;
            if (dx0 == 0 && dx1 == w) {
                size_t n = (size_t)(dy1 - dy0) * rowbytes;
                ssize_t got = pread(fb_fd, stage_buf + (size_t)dy0 * rowbytes, n,
                                    (off_t)(fb_off + (size_t)dy0 * rowbytes));
                if (got == (ssize_t)n)
                    for (int y = dy0; y < dy1; y++)
                        memcpy(bufs[next].map + (size_t)y * bufs[next].pitch, stage_buf + (size_t)y * rowbytes, rowbytes);
            } else {
                for (int y = dy0; y < dy1; y++) {
                    size_t off = (size_t)fb_off + ((size_t)y * w + (size_t)dx0) * 4;
                    size_t n = (size_t)(dx1 - dx0) * 4;
                    if (pread(fb_fd, stage_buf + (size_t)y * rowbytes + (size_t)dx0 * 4, n, (off_t)off) == (ssize_t)n)
                        memcpy(bufs[next].map + (size_t)y * bufs[next].pitch + (size_t)dx0 * 4,
                               stage_buf + (size_t)y * rowbytes + (size_t)dx0 * 4, n);
                }
            }
        } else if (fb_fd >= 0 && (size_t)bufs[next].pitch == (size_t)w * 4) {
            size_t rowbytes = (size_t)w * 4;
            if (dx0 == 0 && dx1 == w) {
                size_t n = (size_t)(dy1 - dy0) * rowbytes;
                ssize_t got = pread(fb_fd, bufs[next].map + (size_t)dy0 * rowbytes, n,
                                    (off_t)(fb_off + (size_t)dy0 * rowbytes));
                if (got != (ssize_t)n) kxlog(0, "fbdir pread short: %zd", got);
            } else {
                for (int y = dy0; y < dy1; y++) {
                    size_t off = (size_t)fb_off + ((size_t)y * w + (size_t)dx0) * 4;
                    size_t n = (size_t)(dx1 - dx0) * 4;
                    pread(fb_fd, bufs[next].map + (size_t)y * rowbytes + (size_t)dx0 * 4, n, (off_t)off);
                }
            }
        } else if (no_shm) {
            XImage *im1 = XGetImage(dpy, root, 0, 0, (unsigned)w, (unsigned)h, AllPlanes, ZPixmap);
            if (im1) { for (int y = 0; y < (int)h; y++) memcpy(bufs[next].map + (size_t)y * bufs[next].pitch, im1->data + (size_t)y * im1->bytes_per_line, (size_t)w * 4); XDestroyImage(im1); }
        } else {
            XShmGetImage(dpy, root, img, 0, 0, AllPlanes);
            if (img)
                for (int y = 0; y < (int)h; y++)
                    memcpy(bufs[next].map + (size_t)y * bufs[next].pitch, img->data + (size_t)y * img->bytes_per_line, (size_t)w * 4);
        }
        unsigned long u1 = now_us();
        if (now_ms() < osd_until) {
            if (0) draw_osd(bufs[next].map, w, h, bufs[next].pitch, "INPUT: XVFB", 3);
        }
        unsigned long u2 = now_us();
        if (drmModePageFlip(li.drm_fd, li.crtc_id, bufs[next].fb, DRM_MODE_PAGE_FLIP_EVENT, NULL) == 0) {
            frames++;
            int wr = wait_flip(li.drm_fd, s, 200);
            if (wr == -2) c_timeout++;
            if (wr == -1) {
                kxlog(1, "revoked during flip (保持连接，回待命)");
                close(li.drm_fd); li.drm_fd = -1;
                goto retry_lease;
            }
            cur = next; c_ok++;
            { static unsigned long a_cap, a_copy, a_flip, n_f; static unsigned long t_last;
              unsigned long u3 = now_us();
              a_cap += (u1 - u0); a_copy += (u2 - u1); a_flip += (u3 - u2); n_f++;
              if (t_last == 0) t_last = u3;
              if (u3 - t_last >= 5000000) {
                  kxlog(2, "frame avg: cap=%luus copy=%luus flip=%luus total=%luus n=%lu -> %.1f fps",
                        a_cap / n_f, a_copy / n_f, a_flip / n_f, (a_cap + a_copy + a_flip) / n_f, n_f,
                        n_f * 1000000.0 / (double)(u3 - t_last));
                  a_cap = a_copy = a_flip = 0; n_f = 0; t_last = u3;
              }
            }
        } else {
            /* PageFlip 在租约 fd 上可能不被支持：退化为 SetCrtc 刷新 */
            if (drmModeSetCrtc(li.drm_fd, li.crtc_id, bufs[next].fb, 0, 0, &li.conn_id, 1, &mode) == 0) {
                frames++; cur = next; c_setcrtc++;
            } else {
                kxlog(0, "SetCrtc(fallback) failed errno=%d (lease dead)", errno);
                close(li.drm_fd); li.drm_fd = -1;
                goto retry_lease;
            }
            wait_flip(li.drm_fd, s, 50);
        }
        unsigned long el = now_ms() - t0;
        if (el >= 30000) {
            kxlog(2, "stats flips=%llu in %lums (%.1f fps)", frames, el, frames * 1000.0 / (double)el);
            frames = 0; t0 = now_ms();
        }
        { unsigned long tn = now_us();
          if (t_report == 0) t_report = tn;
          if (tn - t_report >= 5000000) {
              kxlog(2, "branches pageflip_ok=%lu setcrtc_fallback=%lu ebusy=%lu fail=%lu timeout=%lu", c_ok, c_setcrtc, c_ebusy, c_fail, c_timeout);
              c_ok = c_setcrtc = c_ebusy = c_fail = c_timeout = 0; t_report = tn;
          }
        }
        if (fps > 0) {
            static unsigned long long next_deadline = 0;
            unsigned long step = (unsigned long)(1000000 / fps);
            unsigned long now = now_us();
            if (next_deadline == 0 || (unsigned long long)now > next_deadline + (unsigned long long)step * 4ULL)
                next_deadline = (unsigned long long)now;
            next_deadline += step;
            if ((unsigned long long)now < next_deadline) {
                struct timespec ts;
                ts.tv_sec = (time_t)(next_deadline / 1000000ULL);
                ts.tv_nsec = (long)((next_deadline % 1000000ULL) * 1000ULL);
                clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
            }
        }
    }
    close(s);
    return 1;
}
