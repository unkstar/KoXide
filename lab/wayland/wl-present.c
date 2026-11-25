/* koxide wayland presenter — export-dmabuf → lease 扫描输出（控制协议 v1） */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <stdint.h>
#include <time.h>
#include <poll.h>
#include <sys/time.h>
#include <sys/mman.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <wayland-client.h>
#include "export-dmabuf-unstable-v1-client.h"
#include "control_proto.h"
#include "osd.h"
#include <stdarg.h>

/* 日志级别：0=error 1=warn 2=info 3=debug */
static int g_log_level = 2;
static const char *g_agent_name = "koxide-agent-wayland";
static unsigned long now_ms_local(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}
static void kxlog(int lvl, const char *fmt, ...) {
    if (lvl > g_log_level) return;
    static const char *tag[] = { "E", "W", "I", "D" };
    fprintf(stderr, "[%s] ", tag[lvl < 0 ? 0 : (lvl > 3 ? 3 : lvl)]);
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc('\n', stderr);
}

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
static uint64_t g_frame_seq = 0;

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

static int kx_hello(void) {
    int s = kxp_connect(NULL);
    if (s < 0) return -1;
    struct kxp_hello hi; memset(&hi, 0, sizeof(hi));
    hi.min_ver = 1; hi.max_ver = 1; hi.caps = KXP_CAP_TOUCH;
    kxp_setstr(&hi.name_len, hi.name, g_agent_name, sizeof(hi.name));
    if (kxp_send(s, KXP_HELLO, 1, &hi, sizeof(hi), -1)) { fprintf(stderr, "hello send fail errno=%d\n", errno); close(s); return -1; }
    uint8_t type; uint32_t req; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
    struct pollfd pf = { s, POLLIN, 0 };
    if (poll(&pf, 1, 2000) <= 0) { fprintf(stderr, "hello poll timeout\n"); close(s); return -1; }
    int hn = kxp_recv(s, &type, &req, pl, &len, NULL);
    if (hn != 1 || type != KXP_HELLO_ACK) { fprintf(stderr, "hello recv=%d type=%d\n", hn, type); close(s); return -1; }
    return s;
}

static int g_bg = 0;
static int g_push_fd = -1;
static uint32_t g_push_conn, g_push_crtc, g_push_seq;


static int kx_poll_wait(int s, int ms) {
    unsigned long deadline = (ms > 0) ? now_ms_local() + (unsigned long)ms : 0;
    for (;;) {
        unsigned long now = now_ms_local();
        if (ms > 0 && now >= deadline) return 0;
        struct pollfd pf = { s, POLLIN, 0 };
        int pr = poll(&pf, 1, (ms > 0) ? (int)(deadline - now) : -1);
        if (pr < 0) return 0;
        if (pr == 0) return 0;                 /* 超时 */
        uint8_t t; uint32_t r; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl); int fd = -1;
        int n = kxp_recv(s, &t, &r, pl, &len, &fd);
        if (n == 0) return -1;                 /* 连接已断 */
        if (n < 0) continue;                   /* 无消息，继续等 */
        if (t == KXP_LEASE_GRANT && fd >= 0) {
            struct kxp_lease_grant *g = (void *)pl;
            g_push_fd = fd; g_push_conn = g->conn_id; g_push_crtc = g->crtc_id; g_push_seq = g->lease_seq;
            fd = -1;   /* 交给主循环 */
            return 2;
        }
        if (t == KXP_PING) kxp_send(s, KXP_PONG, r, NULL, 0, -1);
        else if (t == KXP_PAUSE_REQ) {
            struct kxp_ack a; memset(&a, 0, sizeof(a)); a.req_id = r; a.status = KXP_OK;
            kxp_send(s, KXP_PAUSE_ACK, r, &a, sizeof(a), -1);
            g_bg = 1;
        } else if (t == KXP_RESUME) { g_bg = 0; return 1; }
        if (fd >= 0) close(fd);
    }
}

static int kx_lease(int s, uint32_t *conn, uint32_t *crtc, drmModeModeInfo *mode) {
    struct kxp_lease_req rq; memset(&rq, 0, sizeof(rq));
    rq.panel_id = 0; rq.backend_id = 1;
    if (!g_bg && kxp_send(s, KXP_LEASE_REQ, 2, &rq, sizeof(rq), -1)) return -1;
    for (int i = 0; i < 40; i++) {
        /* 安全重试：后台状态每 ~10 秒也尝试一次，避免租约空闲却无人申请 */
        if (g_bg && (i % 5 == 4)) kxp_send(s, KXP_LEASE_REQ, 2, &rq, sizeof(rq), -1);
        struct pollfd pf = { s, POLLIN, 0 };
        if (poll(&pf, 1, 2000) <= 0) return -1;
        uint8_t type; uint32_t req; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl); int fd = -1;
        int n = kxp_recv(s, &type, &req, pl, &len, &fd);
        if (n <= 0) { fprintf(stderr, "lease recv=%d\n", n); return -1; }
        if (type == KXP_PAUSE_REQ) {
            struct kxp_ack a; memset(&a, 0, sizeof(a)); a.req_id = req; a.status = KXP_OK;
            kxp_send(s, KXP_PAUSE_ACK, req, &a, sizeof(a), -1);
            g_bg = 1;
            kxlog(2, "PAUSE: 进入后台");
            continue;
        }
        if (type == KXP_RESUME) { g_bg = 0; kxlog(2, "RESUME: 回前台，立即申请"); kxp_send(s, KXP_LEASE_REQ, 2, &rq, sizeof(rq), -1); continue; }
        if (type == KXP_PANEL_INFO) continue;
        if (type == KXP_NACK) { struct kxp_nack *nk = (void *)pl; fprintf(stderr, "lease nack err=%u\n", nk->error); return -1; }
        if (type == KXP_LEASE_GRANT && fd >= 0) {
            struct kxp_lease_grant *g = (void *)pl;
            *conn = g->conn_id; *crtc = g->crtc_id;
            drmModeConnectorPtr c = drmModeGetConnector(fd, *conn);
            if (!c || !c->count_modes) { if (c) drmModeFreeConnector(c); close(fd); return -1; }
            *mode = c->modes[g->mode_index < (uint32_t)c->count_modes ? g->mode_index : 0];
            drmModeFreeConnector(c);
            kxlog(2, "lease fd=%d crtc=%u %dx%d seq=%u", fd, *crtc, mode->hdisplay, mode->vdisplay, g->lease_seq);
            return fd;
        }
        if (type == KXP_PING) kxp_send(s, KXP_PONG, req, NULL, 0, -1);
    }
    return -1;
}

static int kx_poll(int s, int *revoked) {
    for (;;) {
        uint8_t type; uint32_t req; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
        int n = kxp_recv(s, &type, &req, pl, &len, NULL);
        if (n < 0) return 0;
        if (n == 0) { *revoked = 1; return 0; }
        switch (type) {
        case KXP_PAUSE_REQ: {
            struct kxp_pause_ack a; memset(&a, 0, sizeof(a));
            a.last_frame = (uint32_t)g_frame_seq; a.accepted = 1;
            kxp_send(s, KXP_PAUSE_ACK, req, &a, sizeof(a), -1);
            kxlog(2, "paused at frame %llu", (unsigned long long)g_frame_seq);
            break;
        }
        case KXP_LEASE_REVOKE: *revoked = 1; break;
        case KXP_PING: kxp_send(s, KXP_PONG, req, NULL, 0, -1); break;
        default: break;
        }
    }
}

static volatile int g_flip_done = 0;

static void on_page_flip(int fd, unsigned int seq, unsigned int tv_sec, unsigned int tv_usec, void *data) {
    (void)fd; (void)seq; (void)tv_sec; (void)tv_usec; (void)data;
    g_flip_done = 1;
}

/* 等上一帧的 flip 完成事件（vsync 节奏）；同时处理租约 socket */
static int wait_flip(int drmfd, int sock, int timeout_ms, int *revoked) {
    struct timeval t0, now;
    gettimeofday(&t0, NULL);
    for (;;) {
        struct pollfd pf[2];
        pf[0].fd = drmfd; pf[0].events = POLLIN; pf[0].revents = 0;
        pf[1].fd = sock;  pf[1].events = POLLIN; pf[1].revents = 0;
        int n = poll(pf, 2, 20);
        if (n < 0) { if (errno == EINTR) continue; return -1; }
        if (pf[1].revents & POLLIN) { kx_poll(sock, revoked); if (*revoked) return -1; }
        if (pf[0].revents & POLLIN) {
            drmEventContext ev;
            memset(&ev, 0, sizeof(ev));
            ev.version = DRM_EVENT_CONTEXT_VERSION;
            ev.page_flip_handler = on_page_flip;
            if (drmHandleEvent(drmfd, &ev) != 0) return -2;  /* 事件处理失败不致命，继续下一帧 */
            if (g_flip_done) { g_flip_done = 0; return 0; }
        }
        gettimeofday(&now, NULL);
        long ms = (now.tv_sec - t0.tv_sec) * 1000 + (now.tv_usec - t0.tv_usec) / 1000;
        if (ms > timeout_ms) return -2;
    }
}

static void slot_release(int drmfd, struct slot *s) {
    if (s->fr) { zwlr_export_dmabuf_frame_v1_destroy(s->fr); s->fr = NULL; }
    if (s->fb) { drmModeRmFB(drmfd, s->fb); s->fb = 0; }
    if (s->handle) { struct drm_gem_close gc = { .handle = s->handle }; drmIoctl(drmfd, DRM_IOCTL_GEM_CLOSE, &gc); s->handle = 0; }
    if (s->fd >= 0) { close(s->fd); s->fd = -1; }
    s->used = 0;
}

static drmModeModeInfo pick_mode(int fd, uint32_t conn, int w, int h) {
    drmModeConnectorPtr c = drmModeGetConnector(fd, conn);
    drmModeModeInfo best; memset(&best, 0, sizeof(best));
    if (c) {
        for (int i = 0; i < c->count_modes; i++)
            if (c->modes[i].hdisplay == w && c->modes[i].vdisplay == h) { best = c->modes[i]; break; }
        if (!best.hdisplay && c->count_modes) best = c->modes[0];
        drmModeFreeConnector(c);
    }
    return best;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    int fps = 30;
    int probe_static = 0;
    int probe_solid = 0;

    int no_flip_event = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--fps") && i + 1 < argc) { fps = atoi(argv[++i]); if (fps < 1) fps = 1; if (fps > 240) fps = 240; }
        else if (!strcmp(argv[i], "--log-level") && i + 1 < argc) { g_log_level = atoi(argv[++i]); if (g_log_level < 0) g_log_level = 0; if (g_log_level > 3) g_log_level = 3; }
        else if (!strcmp(argv[i], "--probe-static")) probe_static = 1;
        else if (!strcmp(argv[i], "--probe-solid")) probe_solid = 1;
        else if (!strcmp(argv[i], "--name") && i + 1 < argc) g_agent_name = argv[++i];
        else if (!strcmp(argv[i], "--no-flip-event")) no_flip_event = 1;
    }
    int frame_us = 1000000 / fps;
    for (int i = 0; i < POOL; i++) pool[i].fd = -1;

    struct wl_display *wl = wl_display_connect(NULL);
    if (!wl) { fprintf(stderr, "wayland connect failed\n"); return 1; }
    struct wl_registry *reg = wl_display_get_registry(wl);
    wl_registry_add_listener(reg, &registry_listener, NULL);
    wl_display_roundtrip(wl);
    wl_display_roundtrip(wl);
    if (!manager || !output) { fprintf(stderr, "missing manager/output\n"); return 1; }
    osd_init(wl, output);

    int s = kx_hello();
    for (;;) {
        if (s < 0) { s = kx_hello(); if (s < 0) { sleep(1); continue; } }
        uint32_t conn = 0, crtc = 0; drmModeModeInfo mode; memset(&mode, 0, sizeof(mode));
        if (g_push_fd >= 0) {
            /* 垫片主动推送的租约：直接使用 */
            int drmfd = g_push_fd; g_push_fd = -1; conn = g_push_conn; crtc = g_push_crtc;
            drmModeConnectorPtr c = drmModeGetConnector(drmfd, conn);
            if (c && c->count_modes) mode = c->modes[0];
            if (c) drmModeFreeConnector(c);
            kxlog(2, "lease fd=%d (pushed) crtc=%u %dx%d seq=%u", drmfd, crtc, mode.hdisplay, mode.vdisplay, g_push_seq);
            goto have_lease;
        }
        int drmfd = kx_lease(s, &conn, &crtc, &mode);
        have_lease:
        if (drmfd < 0) {
            int wr = kx_poll_wait(s, -1);
            kxlog(2, "standby wait=%d errno=%d", wr, errno);
            if (wr < 0) { close(s); s = -1; }
            continue;
        }  /* 保持连接，等待租约（NACK 后仍保持注册） */


        if (probe_solid) {
            uint32_t h = 0, pitch = 0, fbs = 0; uint64_t size = 0;
            int rc1 = drmModeCreateDumbBuffer(drmfd, mode.hdisplay, mode.vdisplay, 32, 0, &h, &pitch, &size);
            if (rc1) kxlog(0, "probe-solid dumb rc=%d errno=%d", rc1, errno);
            int rc2 = rc1 ? -1 : drmModeAddFB(drmfd, mode.hdisplay, mode.vdisplay, 24, 32, pitch, h, &fbs);
            if (!rc1 && rc2) kxlog(0, "probe-solid addfb rc=%d errno=%d", rc2, errno);
            if (rc1 == 0 && rc2 == 0) {
                uint64_t off = 0; void *map = NULL;
                if (drmModeMapDumbBuffer(drmfd, h, &off) == 0)
                    map = mmap(NULL, (size_t)pitch * mode.vdisplay, PROT_READ | PROT_WRITE, MAP_SHARED, drmfd, (off_t)off);
                if (map && map != MAP_FAILED) {
                    unsigned char *px = (unsigned char *)map;
                    for (uint32_t y = 0; y < mode.vdisplay; y++) {
                        unsigned char *row = px + (size_t)y * pitch;
                        int band = (int)(y * 8 / mode.vdisplay);
                        for (uint32_t x = 0; x < mode.hdisplay; x++) {
                            unsigned char *q = row + (size_t)x * 4;
                            q[0] = (unsigned char)(band & 1 ? 255 : 0);
                            q[1] = (unsigned char)(band & 2 ? 255 : 0);
                            q[2] = (unsigned char)(band & 4 ? 255 : 0);
                            q[3] = 255;
                        }
                    }
                    drmModeSetCrtc(drmfd, crtc, fbs, 0, 0, &conn, 1, &mode);
                    kxlog(2, "probe-solid: fb=%u flipping at %d fps event=%d", fbs, fps, !no_flip_event);
                    int srev = 0;
                    unsigned long long n = 0, errs = 0; unsigned long t0 = now_ms_local();
                    while (!srev) {
                        osd_tick();
                        if (kx_poll(s, &srev) == 0 && srev) break;
                        int pr = drmModePageFlip(drmfd, crtc, fbs, no_flip_event ? 0 : DRM_MODE_PAGE_FLIP_EVENT, NULL);
                        if (pr == 0) {
                            if (!no_flip_event) {
                                int w = wait_flip(drmfd, s, 200, &srev);
                                if (w == -1) break;
                                if (w == -2) { errs++; kxlog(1, "solid flip wait timeout"); }
                            }
                        } else { errs++; kxlog(0, "solid PageFlip rc=%d errno=%d", pr, errno); }
                        n++;
                        unsigned long el = now_ms_local() - t0;
                        if (el >= 5000) { kxlog(2, "solid flips=%llu errs=%llu in %lums (%.1f fps)", n, errs, el, n * 1000.0 / (double)el); n = 0; errs = 0; t0 = now_ms_local(); }
                        if (no_flip_event) usleep(frame_us);
                    }
                }
            }
            break;
        }
        int first = 1, revoked = 0, flip_pending = 0;
        unsigned long long stat_flips = 0, stat_errs = 0;
        unsigned long stat_t0 = now_ms_local();
        while (!revoked) {
            osd_tick();
            if (kx_poll(s, &revoked) == 0 && revoked) break;
            memset(&fs, 0, sizeof(fs));
            struct zwlr_export_dmabuf_frame_v1 *fr = zwlr_export_dmabuf_manager_v1_capture_output(manager, 0, output);
            zwlr_export_dmabuf_frame_v1_add_listener(fr, &frame_listener, NULL);
            while (fs.ready == 0) {
                if (wl_display_dispatch(wl) < 0) { revoked = 1; break; }
            }
            if (revoked) { zwlr_export_dmabuf_frame_v1_destroy(fr); break; }
            if (fs.ready < 0 || fs.n < 1 || fs.fd[0] < 0) { zwlr_export_dmabuf_frame_v1_destroy(fr); continue; }

            struct slot *sl = &pool[idx];
            slot_release(drmfd, sl);
            uint32_t handle = 0;
            if (drmPrimeFDToHandle(drmfd, fs.fd[0], &handle)) {
                zwlr_export_dmabuf_frame_v1_destroy(fr); close(fs.fd[0]); usleep(200000); continue;
            }
            if (fs.width != (uint32_t)mode.hdisplay || fs.height != (uint32_t)mode.vdisplay) {
                drmModeModeInfo pm = pick_mode(drmfd, conn, fs.width, fs.height);
                if (pm.hdisplay) mode = pm;
            }
            uint32_t hs[4] = { handle, 0, 0, 0 }, ps[4] = { fs.stride[0], 0, 0, 0 }, os[4] = { fs.offset[0], 0, 0, 0 };
            uint64_t mod = ((uint64_t)fs.mod_hi << 32) | fs.mod_lo;
            uint32_t fb = 0; int rc;
            if (mod == 0) rc = drmModeAddFB2(drmfd, fs.width, fs.height, fs.format, hs, ps, os, &fb, 0);
            else { uint64_t mods[4] = { mod, 0, 0, 0 };
                   rc = drmModeAddFB2WithModifiers(drmfd, fs.width, fs.height, fs.format, hs, ps, os, mods, &fb, DRM_MODE_FB_MODIFIERS); }
            if (rc) { zwlr_export_dmabuf_frame_v1_destroy(fr); close(fs.fd[0]); usleep(300000); continue; }

            sl->fr = fr; sl->handle = handle; sl->fb = fb; sl->fd = fs.fd[0]; sl->used = 1;
            int krc;
            if (first) {
                krc = drmModeSetCrtc(drmfd, crtc, fb, 0, 0, &conn, 1, &mode);
                if (krc == 0) {
                    first = 0;
                    g_frame_seq++;
                    struct kxp_first fst; memset(&fst, 0, sizeof(fst));
                    fst.lease_seq = 0; fst.frame_seq = (uint32_t)g_frame_seq;
                    kxp_send(s, KXP_FIRST_FRAME, 3, &fst, sizeof(fst), -1);
                    kxlog(2, "SetCrtc ok fb=%u", fb);
                    osd_show(3000);
                } else kxlog(0, "SetCrtc failed rc=%d errno=%d", krc, errno);
            } else {
                /* 双缓冲流水：先把上一帧的完成事件收掉，再提交这一帧；
                   抓帧与上一帧的扫描输出重叠，避免每帧丢一个 vblank */
                if (flip_pending) {
                    int w = wait_flip(drmfd, s, 200, &revoked);
                    if (w == -1) break;
                    if (w == -2) kxlog(1, "flip wait timeout frame=%llu", (unsigned long long)g_frame_seq);
                    flip_pending = 0;
                }
                krc = drmModePageFlip(drmfd, crtc, fb, DRM_MODE_PAGE_FLIP_EVENT, NULL);
                if (krc == 0) {
                    g_frame_seq++;
                    flip_pending = 1;
                } else if (errno == EBUSY) {
                    int rv = 0;
                    wait_flip(drmfd, s, 100, &rv);
                    if (rv) break;
                    krc = drmModePageFlip(drmfd, crtc, fb, DRM_MODE_PAGE_FLIP_EVENT, NULL);
                    if (krc == 0) { g_frame_seq++; flip_pending = 1; }
                } else {
                    kxlog(0, "PageFlip failed rc=%d errno=%d frame=%llu", krc, errno, (unsigned long long)g_frame_seq);
                }
            }
            if (probe_static) {
                uint32_t fixed_fb = fb;
                unsigned long long n = 0, errs = 0;
                unsigned long t0 = now_ms_local();
                kxlog(2, "probe-static: flipping fixed fb=%u", fixed_fb);
                while (!revoked) {
                    osd_tick();
                    if (kx_poll(s, &revoked) == 0 && revoked) break;
                    int pr2 = drmModePageFlip(drmfd, crtc, fixed_fb, DRM_MODE_PAGE_FLIP_EVENT, NULL);
                    if (pr2 == 0) {
                        int w = wait_flip(drmfd, s, 200, &revoked);
                        if (w == -1) break;
                        if (w == -2) { errs++; kxlog(1, "probe flip wait timeout"); }
                    } else {
                        errs++;
                        kxlog(0, "probe PageFlip rc=%d errno=%d", pr2, errno);
                        int rv = 0; wait_flip(drmfd, s, 100, &rv);
                    }
                    n++;
                    unsigned long el = now_ms_local() - t0;
                    if (el >= 5000) {
                        kxlog(2, "probe flips=%llu errs=%llu in %lums (%.1f fps)",
                              n, errs, el, n * 1000.0 / (double)el);
                        n = 0; errs = 0; t0 = now_ms_local();
                    }
                    usleep(frame_us);
                }
                break;
            }
            if (krc != 0 && errno == EBUSY) { int rv = 0; wait_flip(drmfd, s, 100, &rv); if (rv) break; idx = (idx + 1) % POOL; continue; }
            if (krc != 0) {
                kxlog(1, "lease lost, re-acquiring");
                for (int k = 0; k < POOL; k++) { slot_release(drmfd, &pool[k]); pool[k].fr = NULL; }
                close(drmfd); drmfd = -1;
                break;
            }
            stat_flips++;
            if (krc != 0) stat_errs++;
            {
                unsigned long el = now_ms_local() - stat_t0;
                if (el >= 30000) {
                    kxlog(2, "stats flips=%llu errs=%llu in %lums (%.1f fps)",
                          stat_flips, stat_errs, el, stat_flips * 1000.0 / (double)el);
                    stat_flips = 0; stat_errs = 0; stat_t0 = now_ms_local();
                }
            }
            idx = (idx + 1) % POOL;
            if (frame_us > 16666) usleep(frame_us);
        }
        for (int k = 0; k < POOL; k++) { if (drmfd >= 0) slot_release(drmfd, &pool[k]); pool[k].fr = NULL; }
        if (drmfd >= 0) { close(drmfd); drmfd = -1; }
        /* 不关闭 s：控制连接与进程同生命周期，让出租约不等于下线 */
        usleep(200000);
    }
    return 0;
}
