/* kx-xvfb — Xvfb 呈现后端（xvfb+pipe / xvfb+dma）：-fbdir 或 XShm 抓帧 + XDamage 局部更新 + DRM lease 翻页 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <errno.h>
#include <stdint.h>
#include <arpa/inet.h>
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
#include <drm/drm_mode.h>
#include <gbm.h>
#include "kx_lease.h"
#include "koxide_text.h"

static int g_log = 2;
static volatile sig_atomic_t g_stop = 0;
static volatile int g_flip_done = 0;

static void on_sig(int sig) { (void)sig; g_stop = 1; }

static void kxlog(int lvl, const char *fmt, ...) {
    if (lvl > g_log) return;
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc('\n', stderr);
}

static unsigned long now_us(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)(ts.tv_sec * 1000000UL + ts.tv_nsec / 1000UL);
}

static unsigned long now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)(ts.tv_sec * 1000UL + ts.tv_nsec / 1000000UL);
}

static void on_page_flip(int fd, unsigned int seq, unsigned int tv_sec, unsigned int tv_usec, void *data) {
    (void)fd; (void)seq; (void)tv_sec; (void)tv_usec; (void)data;
    g_flip_done = 1;
}

static void draw_osd(uint8_t *buf, uint32_t w, uint32_t h, uint32_t pitch, const char *text, int scale) {
    if (!buf || !text || !*text) return;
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
            q[0] = (uint8_t)(q[0] * 15 / 100);
            q[1] = (uint8_t)(q[1] * 15 / 100);
            q[2] = (uint8_t)(q[2] * 15 / 100);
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

struct buf {
    uint32_t handle, fb, pitch;
    size_t map_size;
    uint8_t *map;
    void *map_data;
    struct gbm_bo *bo;
};

static void destroy_buf(int drmfd, struct buf *b, int use_dma) {
    if (use_dma) {
        if (b->bo && b->map_data) { gbm_bo_unmap(b->bo, b->map_data); b->map_data = NULL; b->map = NULL; }
        if (b->fb && drmfd >= 0) { drmModeRmFB(drmfd, b->fb); b->fb = 0; }
        if (b->handle && drmfd >= 0) {
            struct drm_gem_close gc = { .handle = b->handle };
            drmIoctl(drmfd, DRM_IOCTL_GEM_CLOSE, &gc);
            b->handle = 0;
        }
        if (b->bo) { gbm_bo_destroy(b->bo); b->bo = NULL; }
    } else {
        if (b->map && b->map != MAP_FAILED && b->map_size) { munmap(b->map, b->map_size); b->map = NULL; b->map_size = 0; }
        if (b->fb && drmfd >= 0) { drmModeRmFB(drmfd, b->fb); b->fb = 0; }
        if (b->handle && drmfd >= 0) {
            struct drm_mode_destroy_dumb dd;
            memset(&dd, 0, sizeof(dd));
            dd.handle = b->handle;
            ioctl(drmfd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
            b->handle = 0;
        }
    }
    memset(b, 0, sizeof(*b));
}

static int make_buf_gbm(struct gbm_device *gbm, int drmfd, uint32_t w, uint32_t h, struct buf *b) {
    memset(b, 0, sizeof(*b));
    b->bo = gbm_bo_create(gbm, w, h, GBM_FORMAT_XRGB8888, GBM_BO_USE_LINEAR | GBM_BO_USE_RENDERING);
    if (!b->bo) { kxlog(0, "gbm_bo_create failed"); return -1; }
    b->pitch = gbm_bo_get_stride(b->bo);
    int fd = gbm_bo_get_fd(b->bo);
    if (fd < 0) { kxlog(0, "gbm_bo_get_fd failed"); destroy_buf(drmfd, b, 1); return -1; }
    if (drmPrimeFDToHandle(drmfd, fd, &b->handle)) {
        kxlog(0, "PrimeFDToHandle failed errno=%d", errno);
        close(fd);
        destroy_buf(drmfd, b, 1);
        return -1;
    }
    uint32_t hs[4] = { b->handle, 0, 0, 0 }, ps[4] = { b->pitch, 0, 0, 0 }, os[4] = { 0, 0, 0, 0 };
    uint64_t mod = gbm_bo_get_modifier(b->bo);
    int rc;
    if (mod == 0 || mod == 0xffffffffffffffffULL)
        rc = drmModeAddFB2(drmfd, w, h, GBM_FORMAT_XRGB8888, hs, ps, os, &b->fb, 0);
    else {
        uint64_t mods[4] = { mod, 0, 0, 0 };
        rc = drmModeAddFB2WithModifiers(drmfd, w, h, GBM_FORMAT_XRGB8888, hs, ps, os, mods, &b->fb, DRM_MODE_FB_MODIFIERS);
    }
    close(fd);
    if (rc) { kxlog(0, "AddFB2 failed rc=%d errno=%d", rc, errno); destroy_buf(drmfd, b, 1); return -1; }
    kxlog(2, "gbm buf: handle=%u fb=%u pitch=%u", b->handle, b->fb, b->pitch);
    return 0;
}

static int make_buf_dumb(int drmfd, uint32_t w, uint32_t h, struct buf *b) {
    memset(b, 0, sizeof(*b));
    uint64_t size = 0;
    if (drmModeCreateDumbBuffer(drmfd, w, h, 32, 0, &b->handle, &b->pitch, &size)) return -1;
    if (drmModeAddFB(drmfd, w, h, 24, 32, b->pitch, b->handle, &b->fb)) { destroy_buf(drmfd, b, 0); return -1; }
    uint64_t off = 0;
    if (drmModeMapDumbBuffer(drmfd, b->handle, &off)) { destroy_buf(drmfd, b, 0); return -1; }
    b->map_size = (size_t)b->pitch * h;
    b->map = mmap(NULL, b->map_size, PROT_READ | PROT_WRITE, MAP_SHARED, drmfd, (off_t)off);
    if (b->map == MAP_FAILED) { b->map = NULL; b->map_size = 0; destroy_buf(drmfd, b, 0); return -1; }
    memset(b->map, 0, b->map_size);
    return 0;
}

/* 返回 0=翻页完成，-1=租约撤销/断连/退出，-2=超时 */
static int wait_flip(int drmfd, int leasesock, int timeout_ms, uint32_t cur_frame, int *disconnected) {
    drmEventContext ev; memset(&ev, 0, sizeof(ev));
    ev.version = DRM_EVENT_CONTEXT_VERSION;
    ev.page_flip_handler = on_page_flip;
    g_flip_done = 0;
    unsigned long t0 = now_ms();
    for (;;) {
        if (g_stop) return -1;
        int kp = kx_poll_ex(leasesock, cur_frame);
        if (kp < 0) { if (disconnected) *disconnected = 1; return -1; }
        if (kp > 0) return -1;
        struct pollfd pf[2] = {
            { drmfd, POLLIN, 0 },
            { leasesock, POLLIN, 0 },
        };
        int pr = poll(pf, 2, 20);
        if (pr < 0) { if (errno == EINTR) continue; return -1; }
        if (pf[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            int kp2 = kx_poll_ex(leasesock, cur_frame);
            if (kp2 < 0) { if (disconnected) *disconnected = 1; return -1; }
            if (kp2 > 0) return -1;
        }
        if (pf[0].revents & POLLIN) {
            if (drmHandleEvent(drmfd, &ev) != 0) return -1;
            if (g_flip_done) { g_flip_done = 0; return 0; }
        }
        if (now_ms() - t0 > (unsigned long)timeout_ms) return -2;
    }
}

/* 解析 Xvfb -fbdir 生成的 XWD 文件偏移（XWD 头部为大端序） */
static int open_fbdir_file(const char *fbdir, uint32_t w, uint32_t h, size_t *out_off) {
    if (!fbdir || !*fbdir) return -1;
    char path[256];
    snprintf(path, sizeof(path), "%s/Xvfb_screen0", fbdir);
    int ffd = open(path, O_RDONLY | O_CLOEXEC);
    if (ffd < 0) { kxlog(0, "fbdir open failed: %s errno=%d", path, errno); return -1; }
    struct stat st;
    if (fstat(ffd, &st) != 0) { close(ffd); return -1; }
    size_t need = (size_t)w * h * 4;
    if ((size_t)st.st_size < need) {
        kxlog(0, "fbdir file too small: %zu < %zu", (size_t)st.st_size, need);
        close(ffd);
        return -1;
    }
    size_t fb_off = 0;
    uint8_t hdr[100];
    if (pread(ffd, hdr, sizeof(hdr), 0) == (ssize_t)sizeof(hdr)) {
        uint32_t header_size_be = 0, ncolors_be = 0;
        memcpy(&header_size_be, hdr + 0, 4);
        memcpy(&ncolors_be, hdr + 76, 4);
        uint32_t header_size = ntohl(header_size_be);
        uint32_t ncolors = ntohl(ncolors_be);
        size_t off = (size_t)header_size + (size_t)ncolors * 12u;
        if (off >= 100 && off + need <= (size_t)st.st_size) {
            fb_off = off;
            kxlog(2, "fbdir capture(xwd): %s size=%zu header=%u ncolors=%u off=%zu",
                  path, (size_t)st.st_size, header_size, ncolors, fb_off);
        }
    }
    if (!fb_off) {
        fb_off = (size_t)st.st_size - need;
        kxlog(1, "fbdir capture(fallback): %s size=%zu off=%zu", path, (size_t)st.st_size, fb_off);
    }
    *out_off = fb_off;
    return ffd;
}

static int capture_x_to_stage(Display *dpy, Window root, XImage *shm_img, int no_shm,
                              int fb_fd, size_t fb_off, uint32_t w, uint32_t h, uint8_t *dst) {
    size_t total = (size_t)w * h * 4;
    if (fb_fd >= 0) {
        return pread(fb_fd, dst, total, (off_t)fb_off) == (ssize_t)total ? 0 : -1;
    }
    if (no_shm || !shm_img) {
        XImage *im = XGetImage(dpy, root, 0, 0, w, h, AllPlanes, ZPixmap);
        if (!im) return -1;
        size_t row = (size_t)w * 4;
        if (row > (size_t)im->bytes_per_line) row = (size_t)im->bytes_per_line;
        uint32_t rows = h < (uint32_t)im->height ? h : (uint32_t)im->height;
        for (uint32_t y = 0; y < rows; y++)
            memcpy(dst + (size_t)y * w * 4, im->data + (size_t)y * im->bytes_per_line, row);
        XDestroyImage(im);
        return 0;
    }
    if (!XShmGetImage(dpy, root, shm_img, 0, 0, AllPlanes)) return -1;
    for (uint32_t y = 0; y < h; y++)
        memcpy(dst + (size_t)y * w * 4, shm_img->data + (size_t)y * shm_img->bytes_per_line, (size_t)w * 4);
    return 0;
}

int main(int argc, char **argv) {
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    signal(SIGPIPE, SIG_IGN);

    const char *disp = ":99";
    int fps = 30;
    int use_dma = 0;
    int no_shm = 0;
    const char *aname = "xvfb-pipe";
    const char *fbdir = NULL;
    for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "--name")) aname = argv[i + 1];
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--display") && i + 1 < argc) disp = argv[++i];
        else if (!strcmp(argv[i], "--fps") && i + 1 < argc) {
            fps = atoi(argv[++i]);
            if (fps < 1) fps = 1;
            if (fps > 240) fps = 240;
        }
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
    uint32_t root_w = (uint32_t)wa.width, root_h = (uint32_t)wa.height;
    kxlog(2, "x11 root %ux%u", root_w, root_h);

    /* XDamage：进程生命周期内仅创建一次 */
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

    /* fbdir 文件与 stage_buf：按 Xvfb 尺寸仅打开/分配一次 */
    size_t fb_off = 0;
    int fb_fd = open_fbdir_file(fbdir, root_w, root_h, &fb_off);
    uint8_t *stage_buf = NULL;
    if (use_dma || fb_fd < 0) stage_buf = malloc((size_t)root_w * root_h * 4);

    /* XShm：仅当未启用 fbdir 且允许 shm 时一次性初始化 */
    XImage *shm_img = NULL;
    XShmSegmentInfo shm;
    memset(&shm, 0, sizeof(shm));
    int shm_attached = 0;
    if (!no_shm && fb_fd < 0) {
        shm_img = XShmCreateImage(dpy, DefaultVisual(dpy, scr), (unsigned)DefaultDepth(dpy, scr),
                                  ZPixmap, NULL, &shm, root_w, root_h);
        if (!shm_img) {
            kxlog(0, "XShmCreateImage failed -> fallback to XGetImage");
            no_shm = 1;
        } else {
            shm.shmid = shmget(IPC_PRIVATE, (size_t)shm_img->bytes_per_line * shm_img->height, IPC_CREAT | 0600);
            if (shm.shmid < 0) {
                kxlog(0, "shmget failed errno=%d -> fallback", errno);
                XDestroyImage(shm_img); shm_img = NULL; no_shm = 1;
            } else {
                shm_img->data = (char *)shmat(shm.shmid, NULL, 0);
                shmctl(shm.shmid, IPC_RMID, NULL); /* 标记自动回收，进程退出后不残留段 */
                if (shm_img->data == (char *)-1) {
                    kxlog(0, "shmat failed errno=%d -> fallback", errno);
                    shm_img->data = NULL; XDestroyImage(shm_img); shm_img = NULL; no_shm = 1;
                } else {
                    shm.shmaddr = shm_img->data; shm.readOnly = False;
                    if (!XShmAttach(dpy, &shm)) {
                        kxlog(0, "XShmAttach failed -> fallback");
                        shmdt(shm.shmaddr); shm_img->data = NULL; XDestroyImage(shm_img); shm_img = NULL; no_shm = 1;
                    } else {
                        XSync(dpy, False);
                        shm_attached = 1;
                        kxlog(2, "XShm ready: %dx%d bpl=%d", shm_img->width, shm_img->height, shm_img->bytes_per_line);
                    }
                }
            }
        }
    }

    /* GBM 设备：dma 模式下进程生命周期内仅打开一次 */
    int gbm_fd = -1;
    struct gbm_device *gbm = NULL;
    if (use_dma) {
        const char *gbm_path = "/dev/dri/card1";
        gbm_fd = open(gbm_path, O_RDWR | O_CLOEXEC);
        if (gbm_fd < 0) {
            gbm_path = "/dev/dri/renderD128";
            kxlog(0, "card1 open failed, falling back to %s", gbm_path);
            gbm_fd = open(gbm_path, O_RDWR | O_CLOEXEC);
        }
        if (gbm_fd < 0) { kxlog(0, "open drm render node failed errno=%d", errno); return 1; }
        gbm = gbm_create_device(gbm_fd);
        if (!gbm) { kxlog(0, "gbm_create_device failed"); close(gbm_fd); return 1; }
        kxlog(2, "dma mode: gbm on %s", gbm_path);
    }

    int s = -1;
    uint32_t total_seq = 0;

    while (!g_stop) {
        if (s < 0) {
            s = kx_connect(aname);
            if (s < 0) { kxlog(2, "connect failed errno=%d", errno); sleep(1); continue; }
            kxlog(2, "connected fd=%d", s);
        }

        struct kx_lease_info li; memset(&li, 0, sizeof(li)); li.drm_fd = -1;
        if (kx_bg) {
            int wr = kx_wait_resume(s, 30000);
            if (wr < 0) { close(s); s = -1; continue; }
            if (wr == 0) {
                /* 30s 兜底：若垫片已空闲或连接半开，尝试一次探活申请 */
                kxlog(3, "standby 30s check");
            }
        }

        int lr = kx_lease_req(s, &li);
        if (lr == -2) { close(s); s = -1; sleep(1); continue; }
        if (lr != 0) {
            kxlog(2, "lease standby (errno=%d, waiting for RESUME)", errno);
            int wr = kx_wait_resume(s, 30000);
            if (wr < 0) { close(s); s = -1; }
            continue;
        }
        kxlog(2, "lease crtc=%u %ux%u seq=%u mode_idx=%u", li.crtc_id, li.w, li.h, li.lease_seq, li.mode_index);

        uint32_t w = li.w ? li.w : root_w;
        uint32_t h = li.h ? li.h : root_h;
        if (w != root_w || h != root_h) {
            kxlog(0, "size mismatch: panel=%ux%u x11=%ux%u", w, h, root_w, root_h);
            w = root_w; h = root_h;
        }

        struct buf bufs[2];
        memset(bufs, 0, sizeof(bufs));
        int alloc_ok = 1;
        for (int i = 0; i < 2; i++) {
            int rc = use_dma ? make_buf_gbm(gbm, li.drm_fd, w, h, &bufs[i])
                             : make_buf_dumb(li.drm_fd, w, h, &bufs[i]);
            if (rc) { kxlog(0, "buffer %d creation failed (dma=%d)", i, use_dma); alloc_ok = 0; break; }
        }
        if (!alloc_ok) {
            for (int i = 0; i < 2; i++) destroy_buf(li.drm_fd, &bufs[i], use_dma);
            close(li.drm_fd);
            sleep(1);
            continue;
        }

        drmModeModeInfo mode; memset(&mode, 0, sizeof(mode));
        {
            drmModeResPtr res = drmModeGetResources(li.drm_fd);
            if (res) {
                for (int i = 0; i < res->count_connectors && !mode.hdisplay; i++) {
                    drmModeConnectorPtr c = drmModeGetConnector(li.drm_fd, res->connectors[i]);
                    if (!c) continue;
                    if (c->connector_id == li.conn_id && c->count_modes) {
                        for (int k = 0; k < c->count_modes; k++)
                            if (c->modes[k].hdisplay == w && c->modes[k].vdisplay == h) { mode = c->modes[k]; break; }
                        if (!mode.hdisplay && li.mode_index < (uint32_t)c->count_modes) mode = c->modes[li.mode_index];
                        if (!mode.hdisplay) mode = c->modes[0];
                    }
                    drmModeFreeConnector(c);
                }
                drmModeFreeResources(res);
            }
        }
        if (!mode.hdisplay) {
            kxlog(0, "no matching mode for %ux%u", w, h);
            for (int i = 0; i < 2; i++) destroy_buf(li.drm_fd, &bufs[i], use_dma);
            close(li.drm_fd);
            sleep(1);
            continue;
        }
        kxlog(2, "mode %ux%u clock=%u", mode.hdisplay, mode.vdisplay, mode.clock);

        int cur = 0;
        /* 首帧抓取并上屏 */
        if (use_dma) {
            if (stage_buf && capture_x_to_stage(dpy, root, shm_img, no_shm, fb_fd, fb_off, w, h, stage_buf) == 0)
                gbm_bo_write(bufs[cur].bo, stage_buf, (size_t)w * h * 4);
        } else if (fb_fd >= 0 && (size_t)bufs[cur].pitch == (size_t)w * 4) {
            (void)pread(fb_fd, bufs[cur].map, (size_t)w * h * 4, (off_t)fb_off);
        } else if (stage_buf && capture_x_to_stage(dpy, root, shm_img, no_shm, fb_fd, fb_off, w, h, stage_buf) == 0) {
            for (uint32_t y = 0; y < h; y++)
                memcpy(bufs[cur].map + (size_t)y * bufs[cur].pitch, stage_buf + (size_t)y * w * 4, (size_t)w * 4);
        }

        if (drmModeSetCrtc(li.drm_fd, li.crtc_id, bufs[cur].fb, 0, 0, &li.conn_id, 1, &mode) != 0) {
            kxlog(0, "SetCrtc failed errno=%d (释放后重新申请)", errno);
            for (int i = 0; i < 2; i++) destroy_buf(li.drm_fd, &bufs[i], use_dma);
            close(li.drm_fd);
            usleep(200000);
            continue;
        }
        kxlog(2, "SetCrtc ok fb=%u", bufs[cur].fb);
        total_seq++;
        {
            struct kxp_first f; memset(&f, 0, sizeof(f));
            f.panel_id = 0; f.lease_seq = li.lease_seq; f.frame_seq = total_seq;
            (void)kxp_send(s, KXP_FIRST_FRAME, 3, &f, sizeof(f), -1);
        }

        /* 双缓冲脏区跟踪：本帧更新 union(curr_dirty, prev_dirty)，防止双缓冲交替闪回旧局部内容 */
        int prev_valid = 0;
        uint32_t px0 = 0, py0 = 0, px1 = w, py1 = h;
        int force_capture = 1;
        unsigned long osd_until = 0;
        int osd_active = 0;
        char osd_text[64] = "";

        unsigned long long frames = 0;
        unsigned long t0 = now_ms();
        unsigned long c_ok = 0, c_timeout = 0, c_setcrtc = 0, t_report = now_us();
        unsigned long a_cap = 0, a_copy = 0, a_flip = 0, n_f = 0, t_last_avg = now_us();
        unsigned long long next_deadline = 0;
        int disconnected = 0;

        while (!g_stop) {
            int kp = kx_poll_ex(s, total_seq);
            if (kp < 0) { disconnected = 1; break; }
            if (kp > 0) { kxlog(1, "lease revoked/paused (保持连接，回待命)"); break; }

            if (kx_osd_ms > 0) {
                snprintf(osd_text, sizeof(osd_text), "%s", kx_osd_text);
                osd_until = now_ms() + kx_osd_ms;
                osd_active = 1;
                kx_osd_ms = 0;
                force_capture = 1;
            }
            if (osd_active && now_ms() >= osd_until) {
                osd_active = 0;
                force_capture = 1; /* 强制刷新两帧擦除 OSD 残留 */
                prev_valid = 1; px0 = 0; py0 = 0; px1 = w; py1 = h;
            }

            unsigned long u0 = now_us();
            int next = (cur + 1) % 2;
            uint32_t dx0 = 0, dy0 = 0, dx1 = w, dy1 = h;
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
                        if (ax0 < 0) ax0 = 0;
                        if (ay0 < 0) ay0 = 0;
                        if (ax1 > (int)w) ax1 = (int)w;
                        if (ay1 > (int)h) ay1 = (int)h;
                        if ((uint32_t)ax0 < dx0) dx0 = (uint32_t)ax0;
                        if ((uint32_t)ay0 < dy0) dy0 = (uint32_t)ay0;
                        if ((uint32_t)ax1 > dx1) dx1 = (uint32_t)ax1;
                        if ((uint32_t)ay1 > dy1) dy1 = (uint32_t)ay1;
                        got_dmg = 1;
                    }
                }
                if (got_dmg) XDamageSubtract(dpy, dmg, None, None);
                if (!got_dmg) { usleep(3000); continue; }
            }
            int was_forced = force_capture;
            force_capture = 0;

            /* 计算双缓冲并集更新区域 */
            uint32_t ux0 = dx0, uy0 = dy0, ux1 = dx1, uy1 = dy1;
            if (!was_forced && prev_valid) {
                if (px0 < ux0) ux0 = px0;
                if (py0 < uy0) uy0 = py0;
                if (px1 > ux1) ux1 = px1;
                if (py1 > uy1) uy1 = py1;
            }
            if (was_forced) {
                prev_valid = 1; px0 = 0; py0 = 0; px1 = w; py1 = h;
            } else {
                prev_valid = 1; px0 = dx0; py0 = dy0; px1 = dx1; py1 = dy1;
            }

            if (use_dma && bufs[next].bo && stage_buf) {
                size_t n_all = (size_t)h * w * 4;
                if (capture_x_to_stage(dpy, root, shm_img, no_shm, fb_fd, fb_off, w, h, stage_buf) == 0) {
                    if (osd_active) draw_osd(stage_buf, w, h, w * 4, osd_text, 3);
                    gbm_bo_write(bufs[next].bo, stage_buf, n_all);
                }
            } else if (fb_fd >= 0 && (size_t)bufs[next].pitch == (size_t)w * 4) {
                size_t rowbytes = (size_t)w * 4;
                if (ux0 == 0 && ux1 == w) {
                    size_t n = (size_t)(uy1 - uy0) * rowbytes;
                    ssize_t got = pread(fb_fd, bufs[next].map + (size_t)uy0 * rowbytes, n,
                                        (off_t)(fb_off + (size_t)uy0 * rowbytes));
                    if (got != (ssize_t)n) kxlog(0, "fbdir pread short: %zd", got);
                } else {
                    for (uint32_t y = uy0; y < uy1; y++) {
                        size_t off = fb_off + ((size_t)y * w + ux0) * 4;
                        size_t n = (size_t)(ux1 - ux0) * 4;
                        (void)pread(fb_fd, bufs[next].map + (size_t)y * rowbytes + (size_t)ux0 * 4, n, (off_t)off);
                    }
                }
                if (osd_active) draw_osd(bufs[next].map, w, h, bufs[next].pitch, osd_text, 3);
            } else if (stage_buf) {
                if (capture_x_to_stage(dpy, root, shm_img, no_shm, fb_fd, fb_off, w, h, stage_buf) == 0) {
                    for (uint32_t y = 0; y < h; y++)
                        memcpy(bufs[next].map + (size_t)y * bufs[next].pitch, stage_buf + (size_t)y * w * 4, (size_t)w * 4);
                    if (osd_active) draw_osd(bufs[next].map, w, h, bufs[next].pitch, osd_text, 3);
                }
            }

            unsigned long u1 = now_us();
            unsigned long u2 = u1;

            if (drmModePageFlip(li.drm_fd, li.crtc_id, bufs[next].fb, DRM_MODE_PAGE_FLIP_EVENT, NULL) == 0) {
                frames++; total_seq++;
                int wr = wait_flip(li.drm_fd, s, 200, total_seq, &disconnected);
                if (wr == -2) c_timeout++;
                if (wr == -1) {
                    kxlog(1, "revoked during flip (保持连接，回待命)");
                    break;
                }
                cur = next; c_ok++;
                unsigned long u3 = now_us();
                a_cap += (u1 - u0); a_copy += (u2 - u1); a_flip += (u3 - u2); n_f++;
                if (u3 - t_last_avg >= 5000000UL && n_f > 0) {
                    kxlog(2, "frame avg: cap=%luus copy=%luus flip=%luus total=%luus n=%lu -> %.1f fps",
                          a_cap / n_f, a_copy / n_f, a_flip / n_f, (a_cap + a_copy + a_flip) / n_f, n_f,
                          n_f * 1000000.0 / (double)(u3 - t_last_avg));
                    a_cap = a_copy = a_flip = 0; n_f = 0; t_last_avg = u3;
                }
            } else {
                /* PageFlip 不受支持或失败：退化为同步 SetCrtc（不空等 flip event） */
                if (drmModeSetCrtc(li.drm_fd, li.crtc_id, bufs[next].fb, 0, 0, &li.conn_id, 1, &mode) == 0) {
                    frames++; total_seq++; cur = next; c_setcrtc++;
                } else {
                    kxlog(0, "SetCrtc(fallback) failed errno=%d (lease dead)", errno);
                    break;
                }
            }

            unsigned long el = now_ms() - t0;
            if (el >= 30000UL) {
                kxlog(2, "stats flips=%llu in %lums (%.1f fps)", frames, el, frames * 1000.0 / (double)el);
                frames = 0; t0 = now_ms();
            }
            unsigned long tn = now_us();
            if (tn - t_report >= 5000000UL) {
                kxlog(2, "branches pageflip_ok=%lu setcrtc_fallback=%lu timeout=%lu", c_ok, c_setcrtc, c_timeout);
                c_ok = c_setcrtc = c_timeout = 0; t_report = tn;
            }
            if (fps > 0) {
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

        for (int i = 0; i < 2; i++) destroy_buf(li.drm_fd, &bufs[i], use_dma);
        close(li.drm_fd);
        li.drm_fd = -1;
        if (disconnected) { close(s); s = -1; }
    }

    if (s >= 0) close(s);
    if (gbm) gbm_device_destroy(gbm);
    if (gbm_fd >= 0) close(gbm_fd);
    if (fb_fd >= 0) close(fb_fd);
    if (stage_buf) free(stage_buf);
    if (shm_attached) { XShmDetach(dpy, &shm); shmdt(shm.shmaddr); }
    if (shm_img) { shm_img->data = NULL; XDestroyImage(shm_img); }
    if (dmg) XDamageDestroy(dpy, dmg);
    XCloseDisplay(dpy);
    return 0;
}
