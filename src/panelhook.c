/* libkoxide-panel (libpanelhook) — Kodi LD_PRELOAD 垫片：隐藏副屏、DRM lease 服务、PM5544 待机、热插拔巡检 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm/drm_mode.h>
#include <sys/stat.h>
#include <signal.h>
#include <poll.h>
#include <grp.h>
#include <ctype.h>
#include <math.h>
#include <zlib.h>
#include "control_proto.h"
#include "koxide_conf.h"
#include "koxide_text.h"

static drmModeResPtr (*real_getresources)(int);
static drmModePlaneResPtr (*real_getplaneresources)(int);
static drmModeConnectorPtr (*real_getconnector)(int, uint32_t);
static void (*real_freeconnector)(drmModeConnectorPtr);
static drmModeCrtcPtr (*real_getcrtc)(int, uint32_t);
static void (*real_freecrtc)(drmModeCrtcPtr);
static int (*real_setmaster)(int);

static pthread_mutex_t g_drm_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_inited = 0;
static int g_disabled = 0;
static int g_render_started = 0;
static int g_server_started = 0;
static volatile int g_render_on = 0;
static volatile int g_panel_gone_notify = 0;

static struct koxide_conf g_conf;
static int g_master_fd = -1;
static uint32_t g_conn_id = 0;
static uint32_t g_crtc_id = 0;
static uint32_t g_plane = 0;
static drmModeModeInfo g_mode;
static uint32_t g_mode_index = 0;
static uint32_t g_w = 0, g_h = 0, g_pitch = 0;
static uint32_t g_fbids[2] = {0, 0};
static uint32_t g_handles[2] = {0, 0};
static size_t g_map_sizes[2] = {0, 0};
static unsigned char *g_maps[2] = {NULL, NULL};
static int g_front = 0;

static int g_lease_active = 0;
static uint32_t g_lessee_id = 0;
static uint32_t g_lease_seq = 1;
static uint32_t g_client_frame = 0;
static char g_standby_banner[64];

static void setup_panel_locked(int fd);
static void cleanup_panel_locked(void);
static void *render_thread(void *arg);
static void *lease_server(void *arg);

static unsigned long now_ms_mono(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)(ts.tv_sec * 1000UL + ts.tv_nsec / 1000000UL);
}

static void shim_log(const char *fmt, ...) {
    static int dir_ok = 0;
    if (!dir_ok) { mkdir("/var/log/koxide", 0755); dir_ok = 1; }
    FILE *f = fopen("/var/log/koxide/panel.log", "a");
    if (!f) f = fopen("/var/log/kodi-panel-shim.log", "a");
    if (!f) return;
    va_list ap; va_start(ap, fmt);
    fprintf(f, "[%ld] ", (long)time(NULL));
    vfprintf(f, fmt, ap);
    fprintf(f, "\n");
    va_end(ap);
    fclose(f);
}

static const char *conf_path_env(void) {
    const char *p = getenv("KOXIDE_CONF");
    return (p && *p) ? p : KX_CONF_PATH;
}

static void init_once(void) {
    if (real_getresources) return;
    const char *cp = conf_path_env();
    if (access(cp, F_OK) != 0) {
        g_disabled = 1;
        shim_log("no config (%s), not taking over", cp);
    }
    if (access("/run/koxide/disabled", F_OK) == 0) {
        g_disabled = 1;
        shim_log("shim disabled by /run/koxide/disabled");
    }
    real_getresources      = dlsym(RTLD_NEXT, "drmModeGetResources");
    real_getplaneresources = dlsym(RTLD_NEXT, "drmModeGetPlaneResources");
    real_getconnector      = dlsym(RTLD_NEXT, "drmModeGetConnector");
    real_freeconnector = dlsym(RTLD_NEXT, "drmModeFreeConnector");
    real_getcrtc       = dlsym(RTLD_NEXT, "drmModeGetCrtc");
    real_freecrtc      = dlsym(RTLD_NEXT, "drmModeFreeCrtc");
    real_setmaster     = dlsym(RTLD_NEXT, "drmSetMaster");
    shim_log("init");
}

static void conn_name(drmModeConnectorPtr c, char *out, size_t cap) {
    const char *t = "?";
    switch (c->connector_type) {
    case DRM_MODE_CONNECTOR_HDMIA: t = "HDMI-A"; break;
    case DRM_MODE_CONNECTOR_HDMIB: t = "HDMI-B"; break;
    case DRM_MODE_CONNECTOR_DisplayPort: t = "DP"; break;
    case DRM_MODE_CONNECTOR_eDP: t = "eDP"; break;
    case DRM_MODE_CONNECTOR_DVID: t = "DVI-D"; break;
    case DRM_MODE_CONNECTOR_VGA: t = "VGA"; break;
    default: break;
    }
    snprintf(out, cap, "%s-%u", t, c->connector_type_id);
}

static int is_main_panel(drmModeConnectorPtr c) {
    if (!c || !g_conf.main_panel[0]) return 0;
    char name[32];
    conn_name(c, name, sizeof(name));
    return strcmp(name, g_conf.main_panel) == 0;
}

static int is_our_panel(drmModeConnectorPtr c) {
    if (!c || c->connection != DRM_MODE_CONNECTED || c->count_modes == 0) return 0;
    if (is_main_panel(c)) return 0;
    if (g_conf.secondary_panel[0]) {
        char name[32];
        conn_name(c, name, sizeof(name));
        return strcmp(name, g_conf.secondary_panel) == 0;
    }
    /* 未指定 secondary_panel 时，默认选第一个 HDMI-A 连接器 */
    return c->connector_type == DRM_MODE_CONNECTOR_HDMIA;
}

static int should_hide_connector(drmModeConnectorPtr c) {
    if (!c) return 0;
    /* 若配置了主屏，隐藏所有非主屏的已连接显示器（动态隐藏集） */
    if (g_conf.main_panel[0]) {
        if (c->connection != DRM_MODE_CONNECTED) return 0;
        return !is_main_panel(c);
    }
    return is_our_panel(c);
}

/* ---- PM5544 位图（4K，gz 压缩，随工程发布） ---- */
static unsigned char *g_pm_rgb = NULL;
static int g_pm_w = 0, g_pm_h = 0;

static void load_pm5544(void) {
    if (g_pm_rgb) return;
    const char *paths[] = {
        "/usr/share/koxide/pm5544_4k.rgb.gz",
        "/opt/panel/pm5544_4k.rgb.gz",
        NULL
    };
    for (int i = 0; paths[i]; i++) {
        gzFile f = gzopen(paths[i], "rb");
        if (!f) continue;
        size_t need = 3840u * 2880u * 3u;
        unsigned char *buf = (unsigned char *)malloc(need);
        if (!buf) { gzclose(f); return; }
        int n = gzread(f, buf, (unsigned)need);
        gzclose(f);
        if (n == (int)need) { g_pm_rgb = buf; g_pm_w = 3840; g_pm_h = 2880; return; }
        free(buf);
    }
}

/* scale-to-fit + 黑边 */
static void blit_pm5544(unsigned char *fb, int W, int H, uint32_t pitch) {
    if (!g_pm_rgb || !fb) return;
    double sx = (double)W / g_pm_w, sy = (double)H / g_pm_h;
    double s = sx < sy ? sx : sy;
    int dw = (int)(g_pm_w * s), dh = (int)(g_pm_h * s);
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    int ox = (W - dw) / 2, oy = (H - dh) / 2;
    for (int y = 0; y < H; y++) {
        unsigned char *row = fb + (size_t)y * pitch;
        memset(row, 0, (size_t)W * 4);
    }
    for (int y = 0; y < dh; y++) {
        int syi = (int)(y / s);
        if (syi >= g_pm_h) syi = g_pm_h - 1;
        const unsigned char *src = g_pm_rgb + (size_t)syi * g_pm_w * 3;
        unsigned char *row = fb + (size_t)(oy + y) * pitch;
        for (int x = 0; x < dw; x++) {
            int sxi = (int)(x / s);
            if (sxi >= g_pm_w) sxi = g_pm_w - 1;
            const unsigned char *sp = src + (size_t)sxi * 3;
            unsigned char *px = row + (size_t)(ox + x) * 4;
            px[0] = sp[2]; px[1] = sp[1]; px[2] = sp[0]; px[3] = 255;
        }
    }
}

static void draw_text_buf(unsigned char *fb, uint32_t w, uint32_t h, uint32_t pitch,
                          int x0, int y0, int scale, const char *text,
                          unsigned char r, unsigned char g, unsigned char b) {
    if (!fb) return;
    int cx = x0;
    for (const char *p = text; *p; p++) {
        int idx = kx_font_index(*p);
        for (int row = 0; row < 7; row++) {
            unsigned char bits = kx_font[idx][row];
            for (int col = 0; col < 5; col++) {
                if (!(bits & (0x10 >> col))) continue;
                for (int sy = 0; sy < scale; sy++)
                    for (int sx = 0; sx < scale; sx++) {
                        int x = cx + col * scale + sx, y = y0 + row * scale + sy;
                        if (x < 0 || y < 0 || x >= (int)w || y >= (int)h) continue;
                        unsigned char *px = fb + (size_t)y * pitch + (size_t)x * 4;
                        px[0] = b; px[1] = g; px[2] = r; px[3] = 255;
                    }
            }
        }
        cx += 6 * scale;
    }
}

/* 必须在持有 g_drm_lock 且 !g_lease_active && g_conn_id != 0 时调用 */
static void draw_standby_locked(void) {
    if (g_master_fd < 0 || !g_conn_id || !g_crtc_id || g_lease_active) return;
    int back = 1 - g_front;
    unsigned char *fb = g_maps[back];
    if (!fb || !g_fbids[back]) return;

    load_pm5544();
    if (g_pm_rgb) {
        blit_pm5544(fb, (int)g_w, (int)g_h, g_pitch);
        double sx = (double)g_w / g_pm_w, sy = (double)g_h / g_pm_h;
        double sc = sx < sy ? sx : sy;
        int dw = (int)(g_pm_w * sc), dh = (int)(g_pm_h * sc);
        int ox = ((int)g_w - dw) / 2, oy = ((int)g_h - dh) / 2;
        int bar_w = (int)(dw * 0.22);
        int bar_h = (int)(dh * 0.070);
        int scale_w = bar_w / (7 * 6 - 1);
        int scale_h = bar_h / 7;
        int scale = scale_w < scale_h ? scale_w : scale_h;
        if (scale < 1) scale = 1;
        int text_w = kx_text_width("STANDBY", scale);
        int tx = ox + dw / 2 - text_w / 2;
        int ty = oy + (int)(dh * 0.128) - (7 * scale) / 2;
        draw_text_buf(fb, g_w, g_h, g_pitch, tx, ty, scale, "STANDBY", 255, 255, 255);
        if (g_standby_banner[0]) {
            int bscale = 3;
            int tw = kx_text_width(g_standby_banner, bscale), th = 7 * bscale, pad = bscale * 3;
            int bw = tw + pad * 2, bh = th + pad * 2;
            int bx0 = (int)g_w - bw - 32, by0 = 32;
            for (int y = 0; y < bh; y++) {
                int yy = by0 + y; if (yy < 0 || yy >= (int)g_h) continue;
                unsigned char *row = fb + (size_t)yy * g_pitch;
                for (int x = 0; x < bw; x++) {
                    int xx = bx0 + x; if (xx < 0 || xx >= (int)g_w) continue;
                    unsigned char *px = row + (size_t)xx * 4;
                    px[0] = 20; px[1] = 20; px[2] = 20; px[3] = 255;
                }
            }
            draw_text_buf(fb, g_w, g_h, g_pitch, bx0 + pad, by0 + pad, bscale, g_standby_banner, 255, 255, 255);
        }
        if (drmModePageFlip(g_master_fd, g_crtc_id, g_fbids[back], 0, NULL) == 0) {
            g_front = back;
        } else if (drmModeSetCrtc(g_master_fd, g_crtc_id, g_fbids[back], 0, 0, &g_conn_id, 1, &g_mode) == 0) {
            g_front = back;
        }
        return;
    }

    int W = (int)g_w, H = (int)g_h;
    int step = W / 32 > 8 ? W / 32 : 8;
    for (int y = 0; y < H; y++) {
        unsigned char *row = fb + (size_t)y * g_pitch;
        int grid = (y % step == 0);
        for (int x = 0; x < W; x++) {
            unsigned char *px = row + (size_t)x * 4;
            unsigned char v = (grid || (x % step == 0)) ? 210 : 128;
            px[0] = v; px[1] = v; px[2] = v; px[3] = 255;
        }
    }
    static const unsigned char bars[6][3] = {{255,255,0},{0,255,255},{0,255,0},{255,0,255},{255,0,0},{0,0,255}};
    int bw = W / 6, by0 = H / 3, bh = H / 6;
    for (int i = 0; i < 6; i++)
        for (int y = by0; y < by0 + bh && y < H; y++) {
            unsigned char *row = fb + (size_t)y * g_pitch;
            for (int x = i * bw; x < (i + 1) * bw && x < W; x++) {
                unsigned char *px = row + (size_t)x * 4;
                px[0] = bars[i][2]; px[1] = bars[i][1]; px[2] = bars[i][0]; px[3] = 255;
            }
        }
    int gy = by0 + bh + H / 40, gh = H / 14;
    for (int i = 0; i < 8; i++) {
        unsigned char v = (unsigned char)(i * 255 / 7);
        for (int y = gy; y < gy + gh && y < H; y++) {
            unsigned char *row = fb + (size_t)y * g_pitch;
            for (int x = i * W / 8; x < (i + 1) * W / 8 && x < W; x++) {
                unsigned char *px = row + (size_t)x * 4;
                px[0] = v; px[1] = v; px[2] = v; px[3] = 255;
            }
        }
    }
    int cx = W / 2, cy = H / 2, rad = (H * 44) / 100;
    for (int a = 0; a < 720; a++) {
        double t = a * 3.14159265 / 360.0;
        int x = (int)(cx + rad * cos(t)), y = (int)(cy + rad * sin(t) * 0.75);
        for (int d = -2; d <= 2; d++) {
            int xx = x + d, yy = y;
            if (xx < 0 || yy < 0 || xx >= W || yy >= H) continue;
            unsigned char *px = fb + (size_t)yy * g_pitch + (size_t)xx * 4;
            px[0] = 255; px[1] = 255; px[2] = 255; px[3] = 255;
        }
    }
    int scale = H / 180 > 1 ? H / 180 : 2;
    draw_text_buf(fb, g_w, g_h, g_pitch, (W - kx_text_width("INPUT: STANDBY", scale)) / 2,
                  H - 12 * scale, scale, "INPUT: STANDBY", 255, 255, 255);
    if (drmModePageFlip(g_master_fd, g_crtc_id, g_fbids[back], 0, NULL) == 0) {
        g_front = back;
    } else if (drmModeSetCrtc(g_master_fd, g_crtc_id, g_fbids[back], 0, 0, &g_conn_id, 1, &g_mode) == 0) {
        g_front = back;
    }
}

static void cleanup_panel_locked(void) {
    if (g_master_fd >= 0) {
        for (int i = 0; i < 2; i++) {
            if (g_maps[i]) { munmap(g_maps[i], g_map_sizes[i]); g_maps[i] = NULL; g_map_sizes[i] = 0; }
            if (g_fbids[i]) { drmModeRmFB(g_master_fd, g_fbids[i]); g_fbids[i] = 0; }
            if (g_handles[i]) {
                struct drm_mode_destroy_dumb dd;
                memset(&dd, 0, sizeof(dd));
                dd.handle = g_handles[i];
                ioctl(g_master_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
                g_handles[i] = 0;
            }
        }
    }
    g_conn_id = 0;
    g_crtc_id = 0;
    g_plane = 0;
    g_w = 0; g_h = 0; g_pitch = 0;
    g_mode_index = 0;
    g_front = 0;
}

static int panel_connector_present_locked(int fd) {
    drmModeResPtr res = real_getresources(fd);
    if (!res) return 0;
    int found = 0;
    for (int i = 0; i < res->count_connectors; i++) {
        drmModeConnectorPtr c = real_getconnector(fd, res->connectors[i]);
        if (is_our_panel(c)) found = 1;
        if (c) real_freeconnector(c);
        if (found) break;
    }
    drmModeFreeResources(res);
    return found;
}

static void hotplug_poll(void) {
    static unsigned long last = 0;
    unsigned long now = now_ms_mono();
    unsigned long interval = g_conf.hotplug_poll_ms >= 500 ? (unsigned long)g_conf.hotplug_poll_ms : 2000UL;
    if (last && now - last < interval) return;
    last = now;

    pthread_mutex_lock(&g_drm_lock);
    if (g_master_fd < 0) { pthread_mutex_unlock(&g_drm_lock); return; }
    if (g_conn_id) {
        drmModeConnectorPtr c = real_getconnector(g_master_fd, g_conn_id);
        int ok = c && c->connection == DRM_MODE_CONNECTED && c->count_modes > 0;
        if (c) real_freeconnector(c);
        if (!ok) {
            shim_log("hotplug: panel gone");
            if (g_lease_active && g_lessee_id) {
                drmModeRevokeLease(g_master_fd, g_lessee_id);
                g_lease_active = 0;
                g_lessee_id = 0;
                g_panel_gone_notify = 1;
            }
            cleanup_panel_locked();
        }
    } else if (panel_connector_present_locked(g_master_fd)) {
        shim_log("hotplug: panel back, re-setup");
        setup_panel_locked(g_master_fd);
    }
    pthread_mutex_unlock(&g_drm_lock);
}

static void *render_thread(void *arg) {
    (void)arg;
    const char *pipe_path = "/opt/panel/frame.pipe";
    int fd = -1;
    int standby = 0;
    for (;;) {
        if (!g_render_on) break;
        if (fd < 0) fd = open(pipe_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            pthread_mutex_lock(&g_drm_lock);
            if (!g_conn_id || g_lease_active) standby = 0;
            else if (!standby) { draw_standby_locked(); standby = 1; }
            pthread_mutex_unlock(&g_drm_lock);
            hotplug_poll();
            usleep(200000);
            continue;
        }
        struct pollfd pf = { fd, POLLIN, 0 };
        int pr = poll(&pf, 1, 200);
        if (pr == 0) {
            pthread_mutex_lock(&g_drm_lock);
            if (!g_conn_id || g_lease_active) standby = 0;
            else if (!standby) { draw_standby_locked(); standby = 1; }
            pthread_mutex_unlock(&g_drm_lock);
            hotplug_poll();
            continue;
        }
        if (pr < 0) { usleep(100000); continue; }
        if (pf.revents & (POLLHUP | POLLERR)) { close(fd); fd = -1; continue; }

        pthread_mutex_lock(&g_drm_lock);
        int skip = (!g_conn_id || g_lease_active);
        size_t fsz = (size_t)g_w * g_h * 4;
        pthread_mutex_unlock(&g_drm_lock);

        if (skip || fsz == 0) {
            char tmp[8192];
            while (read(fd, tmp, sizeof(tmp)) > 0) { }
            standby = 0;
            continue;
        }

        /* 兼容遗留 FIFO 路径：先读到临时堆缓冲，再持锁写入 back buffer 并翻页 */
        unsigned char *tmpbuf = (unsigned char *)malloc(fsz);
        if (!tmpbuf) { usleep(100000); continue; }
        size_t off = 0;
        while (off < fsz) {
            ssize_t n = read(fd, tmpbuf + off, fsz - off);
            if (n > 0) { off += (size_t)n; continue; }
            if (n == 0) break;
            if (errno == EAGAIN || errno == EWOULDBLOCK) { usleep(2000); continue; }
            if (errno == EINTR) continue;
            break;
        }
        if (off == fsz) {
            pthread_mutex_lock(&g_drm_lock);
            if (g_conn_id && !g_lease_active) {
                int back = 1 - g_front;
                if (g_maps[back] && g_fbids[back] && (size_t)g_w * g_h * 4 == fsz) {
                    for (uint32_t y = 0; y < g_h; y++)
                        memcpy(g_maps[back] + (size_t)y * g_pitch, tmpbuf + (size_t)y * g_w * 4, (size_t)g_w * 4);
                    if (drmModePageFlip(g_master_fd, g_crtc_id, g_fbids[back], 0, NULL) == 0)
                        g_front = back;
                    standby = 0;
                }
            }
            pthread_mutex_unlock(&g_drm_lock);
        }
        free(tmpbuf);
    }
    if (fd >= 0) close(fd);
    return NULL;
}

/* ---- DRM lease 服务：二进制协议 v1，多 agent 注册 + 纯 Pull 协商切换 + 超时回退 ---- */
#define MAX_AGENTS 8
struct agent {
    int fd;
    char name[32];
    uint32_t caps;
    int used;
    int invalid;
    int first_frame_seen;
    int miss;
    unsigned long last_ok;
};
static struct agent g_agents[MAX_AGENTS];
static int g_holder = -1;
static char g_preferred[32];
static unsigned long g_pref_deadline = 0;
static int g_sw_active = 0;
static int g_sw_stage = 0; /* 1=等待目标租约与首帧，2=no-signal 停留后回退 */
static char g_sw_target[32];
static char g_sw_prev[32];
static unsigned long g_sw_deadline = 0;

static void draw_no_signal_banner(const char *target) {
    pthread_mutex_lock(&g_drm_lock);
    if (target && *target) snprintf(g_standby_banner, sizeof(g_standby_banner), "INPUT: %s - NO SIGNAL", target);
    else g_standby_banner[0] = 0;
    draw_standby_locked();
    pthread_mutex_unlock(&g_drm_lock);
}

static void reclaim_crtc(void) {
    pthread_mutex_lock(&g_drm_lock);
    if (g_master_fd >= 0 && g_crtc_id && g_conn_id && g_fbids[g_front]) {
        int rc = drmModeSetCrtc(g_master_fd, g_crtc_id, g_fbids[g_front], 0, 0, &g_conn_id, 1, &g_mode);
        shim_log("reclaim setcrtc rc=%d errno=%d", rc, errno);
    }
    pthread_mutex_unlock(&g_drm_lock);
}

static void send_panel_info(int c, uint32_t req) {
    uint8_t buf[KXP_MAX_PAYLOAD]; memset(buf, 0, sizeof(buf));
    struct kxp_panel_info *pi = (struct kxp_panel_info *)buf;
    pi->panel_id = 0;

    pthread_mutex_lock(&g_drm_lock);
    pi->w = (uint16_t)g_mode.hdisplay;
    pi->h = (uint16_t)g_mode.vdisplay;
    int mfd = g_master_fd;
    uint32_t cid = g_conn_id;
    pthread_mutex_unlock(&g_drm_lock);

    uint8_t *q = buf + sizeof(*pi);
    uint16_t n = 0;
    if (mfd >= 0 && cid) {
        drmModeConnectorPtr cn = real_getconnector(mfd, cid);
        if (cn) {
            for (int i = 0; i < cn->count_modes && n < 32; i++) {
                struct { uint16_t w, h, r; } m;
                m.w = (uint16_t)cn->modes[i].hdisplay;
                m.h = (uint16_t)cn->modes[i].vdisplay;
                m.r = (uint16_t)cn->modes[i].vrefresh;
                memcpy(q, &m, sizeof(m)); q += sizeof(m); n++;
            }
            real_freeconnector(cn);
        }
    }
    pi->mode_count = n;
    (void)kxp_send(c, KXP_PANEL_INFO, req, buf, (uint32_t)(q - buf), -1);
}

static void send_osd(int fd, const char *text, uint32_t duration_ms) {
    if (fd < 0 || !text || !*text) return;
    struct kxp_osd o; memset(&o, 0, sizeof(o));
    o.panel_id = 0;
    o.duration_ms = duration_ms;
    kxp_setstr(&o.text_len, o.text, text, sizeof(o.text));
    (void)kxp_send(fd, KXP_OSD_SHOW, 0, &o, sizeof(o), -1);
}

static void agent_reap(void) {
    static unsigned long last = 0;
    unsigned long now = now_ms_mono();
    if (last == 0) last = now;
    if (now - last < 3000) return;
    last = now;
    for (int i = 0; i < MAX_AGENTS; i++) {
        if (!g_agents[i].used || i == g_holder) continue;
        if (g_agents[i].last_ok && now - g_agents[i].last_ok < 5000) g_agents[i].miss = 0;
        g_agents[i].miss++;
        (void)kxp_send(g_agents[i].fd, KXP_PING, 0, NULL, 0, -1);
    }
}

static void agent_drop(int i) {
    if (i < 0 || i >= MAX_AGENTS) return;
    if (g_agents[i].used) {
        close(g_agents[i].fd);
        memset(&g_agents[i], 0, sizeof(g_agents[i]));
        g_agents[i].fd = -1;
    }
    if (g_holder == i) g_holder = -1;
}

static int agent_index(const char *name) {
    for (int i = 0; i < MAX_AGENTS; i++)
        if (g_agents[i].used && strcmp(g_agents[i].name, name) == 0) return i;
    return -1;
}

static int agent_add(int fd, const char *name, uint32_t caps) {
    for (int i = 0; i < MAX_AGENTS; i++) {
        if (!g_agents[i].used) {
            memset(&g_agents[i], 0, sizeof(g_agents[i]));
            g_agents[i].fd = fd;
            g_agents[i].used = 1;
            g_agents[i].caps = caps;
            g_agents[i].last_ok = now_ms_mono();
            snprintf(g_agents[i].name, sizeof(g_agents[i].name), "%s", name);
            return i;
        }
    }
    return -1;
}

static void force_revoke(const char *why) {
    pthread_mutex_lock(&g_drm_lock);
    int active = g_lease_active;
    pthread_mutex_unlock(&g_drm_lock);
    if (!active) return;

    int h = g_holder;
    if (h >= 0 && g_agents[h].used) {
        unsigned long pto = g_conf.pause_timeout_ms >= 500 ? (unsigned long)g_conf.pause_timeout_ms : 3000UL;
        struct kxp_pause_req pr; memset(&pr, 0, sizeof(pr));
        pr.panel_id = 0; pr.timeout_ms = (uint32_t)pto; pr.reason = KXP_PAUSE_SWITCH;
        (void)kxp_send(g_agents[h].fd, KXP_PAUSE_REQ, 0, &pr, sizeof(pr), -1);
        unsigned long deadline = now_ms_mono() + pto;
        int got_ack = 0;
        for (;;) {
            unsigned long now = now_ms_mono();
            if (now >= deadline) break;
            struct pollfd pf = { g_agents[h].fd, POLLIN, 0 };
            int p = poll(&pf, 1, (int)(deadline - now));
            if (p <= 0) { if (p < 0 && errno == EINTR) continue; break; }
            uint8_t type = 0; uint32_t req = 0; uint8_t pl[256]; uint32_t len = sizeof(pl);
            int n = kxp_recv(g_agents[h].fd, &type, &req, pl, &len, NULL);
            if (n == 0) { got_ack = 1; break; }
            if (n < 0) continue;
            g_agents[h].last_ok = now_ms_mono();
            if (type == KXP_PAUSE_ACK) { got_ack = 1; break; }
            if (type == KXP_PING) (void)kxp_send(g_agents[h].fd, KXP_PONG, req, NULL, 0, -1);
        }
        if (!got_ack) shim_log("pause timeout (%lums) from %s, forcing revoke", pto, g_agents[h].name);
    }

    pthread_mutex_lock(&g_drm_lock);
    int rc = 0;
    uint32_t lid = g_lessee_id;
    if (g_master_fd >= 0 && lid) rc = drmModeRevokeLease(g_master_fd, lid);
    shim_log("revoke lease id=%u rc=%d (%s)", lid, rc, why);
    g_lease_active = 0;
    g_lessee_id = 0;
    pthread_mutex_unlock(&g_drm_lock);

    reclaim_crtc();
    if (h >= 0 && g_agents[h].used) {
        struct kxp_revoke rv; memset(&rv, 0, sizeof(rv)); rv.reason = 1;
        (void)kxp_send(g_agents[h].fd, KXP_LEASE_REVOKE, 0, &rv, sizeof(rv), -1);
    }
    g_holder = -1;
}

static void broadcast_resume(void) {
    for (int k = 0; k < MAX_AGENTS; k++) {
        if (!g_agents[k].used || g_agents[k].invalid) continue;
        (void)kxp_send(g_agents[k].fd, KXP_RESUME, 0, NULL, 0, -1);
        shim_log("broadcast RESUME to %s", g_agents[k].name);
    }
}

static void switch_tick(void) {
    if (!g_sw_active) return;
    unsigned long now = now_ms_mono();
    if (now < g_sw_deadline) return;

    if (g_sw_stage == 1) {
        int ti = agent_index(g_sw_target);
        if (ti >= 0) {
            g_agents[ti].invalid = 1;
            if (g_holder == ti) force_revoke("first-frame-timeout");
        }
        shim_log("switch timeout -> %s (no signal), marking invalid, fallback -> %s",
                 g_sw_target, g_sw_prev[0] ? g_sw_prev : "<auto>");
        g_preferred[0] = 0;
        draw_no_signal_banner(g_sw_target);
        unsigned long hold = g_conf.no_signal_ms > 0 ? (unsigned long)g_conf.no_signal_ms : 5000UL;
        g_sw_stage = 2;
        g_sw_deadline = now + hold;
    } else if (g_sw_stage == 2) {
        g_sw_active = 0;
        g_sw_stage = 0;
        pthread_mutex_lock(&g_drm_lock);
        g_standby_banner[0] = 0;
        pthread_mutex_unlock(&g_drm_lock);
        if (g_sw_prev[0]) {
            int pi = agent_index(g_sw_prev);
            if (pi >= 0 && !g_agents[pi].invalid) {
                snprintf(g_preferred, sizeof(g_preferred), "%s", g_sw_prev);
                unsigned long gto = g_conf.grant_timeout_ms >= 1000 ? (unsigned long)g_conf.grant_timeout_ms : 10000UL;
                g_pref_deadline = now + gto;
                (void)kxp_send(g_agents[pi].fd, KXP_RESUME, 0, NULL, 0, -1);
                shim_log("switch fallback -> %s", g_sw_prev);
                return;
            }
        }
        broadcast_resume();
    }
}

static int grant_to(int i, uint32_t req) {
    if (i < 0 || i >= MAX_AGENTS || !g_agents[i].used) return -1;

    pthread_mutex_lock(&g_drm_lock);
    if (!g_conn_id || g_lease_active || g_master_fd < 0) {
        pthread_mutex_unlock(&g_drm_lock);
        return -1;
    }
    uint32_t objs[3] = { g_crtc_id, g_conn_id, g_plane };
    struct drm_mode_create_lease cl; memset(&cl, 0, sizeof(cl));
    cl.object_ids = (uint64_t)(uintptr_t)objs;
    cl.object_count = 3;
    cl.flags = 0;
    int rc = ioctl(g_master_fd, DRM_IOCTL_MODE_CREATE_LEASE, &cl);
    int saved_err = errno;
    uint32_t conn_id = g_conn_id, crtc_id = g_crtc_id, plane_id = g_plane, mode_idx = g_mode_index;
    if (rc == 0) {
        g_lessee_id = cl.lessee_id;
        g_lease_active = 1;
    }
    pthread_mutex_unlock(&g_drm_lock);

    shim_log("create_lease rc=%d errno=%d lessee=%u", rc, saved_err, cl.lessee_id);
    if (rc < 0) {
        struct kxp_nack n; memset(&n, 0, sizeof(n)); n.req_id = req; n.error = KXP_INTERNAL;
        (void)kxp_send(g_agents[i].fd, KXP_NACK, req, &n, sizeof(n), -1);
        return -1;
    }

    send_panel_info(g_agents[i].fd, req);
    struct kxp_lease_grant g; memset(&g, 0, sizeof(g));
    g.panel_id = 0;
    g.conn_id = conn_id; g.crtc_id = crtc_id; g.plane_id = plane_id;
    g.lease_seq = g_lease_seq++;
    g.mode_index = mode_idx;

    int send_rc = kxp_send(g_agents[i].fd, KXP_LEASE_GRANT, req, &g, sizeof(g), (int)cl.fd);
    close((int)cl.fd);
    if (send_rc != 0) {
        shim_log("grant_to %s send failed, revoking lessee=%u", g_agents[i].name, cl.lessee_id);
        pthread_mutex_lock(&g_drm_lock);
        if (g_master_fd >= 0) drmModeRevokeLease(g_master_fd, cl.lessee_id);
        g_lease_active = 0;
        g_lessee_id = 0;
        pthread_mutex_unlock(&g_drm_lock);
        reclaim_crtc();
        return -1;
    }

    g_holder = i;
    g_agents[i].first_frame_seen = 0;
    g_preferred[0] = 0;
    pthread_mutex_lock(&g_drm_lock);
    g_standby_banner[0] = 0;
    pthread_mutex_unlock(&g_drm_lock);
    shim_log("lease granted seq=%u to %s", g.lease_seq, g_agents[i].name);

    /* 广播后台信号：让其他源保持待命，等待 RESUME 再申请 */
    for (int k = 0; k < MAX_AGENTS; k++) {
        if (!g_agents[k].used || k == i) continue;
        struct kxp_pause_req pr; memset(&pr, 0, sizeof(pr));
        pr.panel_id = 0; pr.timeout_ms = 0; pr.reason = KXP_PAUSE_BG;
        (void)kxp_send(g_agents[k].fd, KXP_PAUSE_REQ, 0, &pr, sizeof(pr), -1);
        shim_log("broadcast background to %s", g_agents[k].name);
    }
    return 0;
}

static void send_status(int c, uint32_t req) {
    struct kxp_status2 st; memset(&st, 0, sizeof(st));
    pthread_mutex_lock(&g_drm_lock);
    st.panel_id = 0;
    st.connected = g_conn_id ? 1 : 0;
    st.conn_id = g_conn_id;
    st.crtc_id = g_crtc_id;
    st.mode_w = g_mode.hdisplay;
    st.mode_h = g_mode.vdisplay;
    st.lease_active = (uint32_t)g_lease_active;
    pthread_mutex_unlock(&g_drm_lock);

    st.lease_seq = g_lease_seq > 1 ? g_lease_seq - 1 : 0;
    st.frame_seq = g_client_frame;
    if (g_holder >= 0 && g_agents[g_holder].used) {
        size_t hl = strlen(g_agents[g_holder].name);
        if (hl > sizeof(st.holder)) hl = sizeof(st.holder);
        st.holder_len = (uint8_t)hl;
        memcpy(st.holder, g_agents[g_holder].name, hl);
        st.holder_caps = g_agents[g_holder].caps;
        struct ucred cr; socklen_t cl = sizeof(cr);
        if (getsockopt(g_agents[g_holder].fd, SOL_SOCKET, SO_PEERCRED, &cr, &cl) == 0)
            st.client_pid = (uint32_t)cr.pid;
    }
    uint16_t n = 0;
    for (int i = 0; i < MAX_AGENTS && n < 8; i++) {
        if (!g_agents[i].used) continue;
        size_t al = strlen(g_agents[i].name);
        if (al > sizeof(st.agents[n])) al = sizeof(st.agents[n]);
        st.agent_len[n] = (uint8_t)al;
        memcpy(st.agents[n], g_agents[i].name, al);
        st.agent_caps[n] = g_agents[i].caps | (g_agents[i].invalid ? KXP_CAP_INVALID : 0u);
        n++;
    }
    st.agent_count = n;
    (void)kxp_send(c, KXP_STATE, req, &st, sizeof(st), -1);
}

static void handle_msg(int i, uint8_t type, uint32_t req, uint8_t *pl, uint32_t len) {
    int fd = (i >= 0 && i < MAX_AGENTS && g_agents[i].used) ? g_agents[i].fd : -1;
    if (fd >= 0) {
        g_agents[i].last_ok = now_ms_mono();
        g_agents[i].miss = 0;
    }
    switch (type) {
    case KXP_HELLO: {
        struct kxp_hello_ack a; memset(&a, 0, sizeof(a));
        a.ver = KXP_VERSION;
        a.caps = KXP_CAP_SESSION_PRESERVING | KXP_CAP_TOUCH | KXP_CAP_HOT_SWITCH;
        kxp_setstr(&a.backend_len, a.backend, "koxide-shim", sizeof(a.backend));
        a.session_preserving = 1;
        if (fd >= 0) (void)kxp_send(fd, KXP_HELLO_ACK, req, &a, sizeof(a), -1);
        break;
    }
    case KXP_LEASE_REQ: {
        if (fd < 0) break;
        if (g_preferred[0] && now_ms_mono() > g_pref_deadline) {
            shim_log("preferred %s timed out, clearing", g_preferred);
            g_preferred[0] = 0;
        }
        pthread_mutex_lock(&g_drm_lock);
        int has_panel = (g_conn_id != 0);
        int active = g_lease_active;
        pthread_mutex_unlock(&g_drm_lock);

        if (!has_panel) {
            struct kxp_nack n; memset(&n, 0, sizeof(n)); n.req_id = req; n.error = KXP_NO_PANEL;
            (void)kxp_send(fd, KXP_NACK, req, &n, sizeof(n), -1);
            break;
        }
        if (g_sw_active && g_sw_stage == 2) {
            struct kxp_nack n; memset(&n, 0, sizeof(n)); n.req_id = req; n.error = KXP_BUSY;
            (void)kxp_send(fd, KXP_NACK, req, &n, sizeof(n), -1);
            break;
        }
        if (active) {
            if (g_preferred[0] && strcmp(g_preferred, g_agents[i].name) == 0 && g_holder != i) {
                shim_log("switch: revoking holder for %s", g_agents[i].name);
                force_revoke("switch");
            } else {
                struct kxp_nack n; memset(&n, 0, sizeof(n)); n.req_id = req; n.error = KXP_BUSY;
                (void)kxp_send(fd, KXP_NACK, req, &n, sizeof(n), -1);
                break;
            }
        } else if (g_preferred[0] && strcmp(g_preferred, g_agents[i].name) != 0) {
            struct kxp_nack n; memset(&n, 0, sizeof(n)); n.req_id = req; n.error = KXP_BUSY;
            (void)kxp_send(fd, KXP_NACK, req, &n, sizeof(n), -1);
            break;
        }
        (void)grant_to(i, req);
        break;
    }
    case KXP_FIRST_FRAME: {
        if (len >= sizeof(struct kxp_first)) {
            struct kxp_first f;
            memcpy(&f, pl, sizeof(f));
            g_client_frame = f.frame_seq;
            shim_log("first frame seq=%u from %s", f.frame_seq, fd >= 0 ? g_agents[i].name : "?");
            if (fd >= 0 && g_holder == i) {
                g_agents[i].first_frame_seen = 1;
                g_agents[i].invalid = 0;
                if (g_sw_active && g_sw_stage == 1 && strcmp(g_agents[i].name, g_sw_target) == 0) {
                    g_sw_active = 0;
                    g_sw_stage = 0;
                    g_preferred[0] = 0;
                    shim_log("switch complete -> %s", g_agents[i].name);
                }
                if (g_conf.osd_ms > 0) {
                    char osd[64];
                    snprintf(osd, sizeof(osd), "INPUT: %s", g_agents[i].name);
                    send_osd(fd, osd, (uint32_t)g_conf.osd_ms);
                }
            }
        }
        break;
    }
    case KXP_PAUSE_ACK:
        break;
    case KXP_LEASE_RELEASE:
        if (g_holder == i) {
            shim_log("client %s released lease", g_agents[i].name);
            force_revoke("release");
            if (!g_preferred[0]) broadcast_resume();
        }
        break;
    case KXP_PING:
        if (fd >= 0) (void)kxp_send(fd, KXP_PONG, req, NULL, 0, -1);
        break;
    case KXP_PONG:
        break;
    default:
        if (fd >= 0) {
            struct kxp_nack n; memset(&n, 0, sizeof(n)); n.req_id = req; n.error = KXP_UNKNOWN_TYPE;
            (void)kxp_send(fd, KXP_NACK, req, &n, sizeof(n), -1);
        }
        break;
    }
}

static void *lease_server(void *arg) {
    (void)arg;
    const char *path = KXP_SOCK_PATH;
    unlink(path);
    int srv = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (srv < 0) { shim_log("lease socket fail errno=%d", errno); return NULL; }
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof(sa.sun_path) - 1);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        shim_log("lease bind fail errno=%d", errno); close(srv); return NULL;
    }
    chmod(path, 0660);
    {
        struct group *gr = getgrnam("koxide");
        if (gr) {
            if (chown(path, 0, gr->gr_gid) == 0) shim_log("socket group: koxide");
        } else {
            shim_log("group koxide missing, socket owned by root:root");
        }
    }
    if (listen(srv, 128) < 0) { shim_log("lease listen fail errno=%d", errno); close(srv); return NULL; }
    for (int i = 0; i < MAX_AGENTS; i++) { memset(&g_agents[i], 0, sizeof(g_agents[i])); g_agents[i].fd = -1; }
    shim_log("lease server v1 on %s", path);

    unsigned long last_hb = now_ms_mono();
    for (;;) {
        /* 处理热插拔线程标记的面板消失通知 */
        if (g_panel_gone_notify) {
            g_panel_gone_notify = 0;
            if (g_holder >= 0 && g_agents[g_holder].used) {
                struct kxp_revoke rv; memset(&rv, 0, sizeof(rv)); rv.reason = KXP_PANEL_GONE;
                (void)kxp_send(g_agents[g_holder].fd, KXP_LEASE_REVOKE, 0, &rv, sizeof(rv), -1);
            }
            g_holder = -1;
        }

        struct pollfd pf[MAX_AGENTS + 1];
        int idx[MAX_AGENTS + 1];
        pf[0].fd = srv; pf[0].events = POLLIN; pf[0].revents = 0;
        int np = 1;
        for (int i = 0; i < MAX_AGENTS; i++) {
            if (!g_agents[i].used) continue;
            pf[np].fd = g_agents[i].fd; pf[np].events = POLLIN; pf[np].revents = 0;
            idx[np] = i; np++;
        }

        unsigned long nowms = now_ms_mono();
        if (nowms - last_hb > 60000UL) {
            last_hb = nowms;
            int used = 0;
            for (int q = 0; q < MAX_AGENTS; q++) if (g_agents[q].used) used++;
            pthread_mutex_lock(&g_drm_lock);
            int act = g_lease_active;
            pthread_mutex_unlock(&g_drm_lock);
            shim_log("loop alive: agents=%d holder=%d active=%d", used, g_holder, act);
        }

        agent_reap();
        switch_tick();
        int pr = poll(pf, (nfds_t)np, 200);
        if (pr < 0) { if (errno == EINTR) continue; usleep(100000); continue; }

        for (int k = 1; k < np; k++) {
            if (!(pf[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            int i = idx[k];
            if (!g_agents[i].used) continue;
            uint8_t type = 0; uint32_t req = 0; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
            int n = kxp_recv(g_agents[i].fd, &type, &req, pl, &len, NULL);
            if (n == 0) {
                shim_log("agent %s gone", g_agents[i].name);
                int was_holder = (g_holder == i);
                agent_drop(i);
                if (was_holder) {
                    pthread_mutex_lock(&g_drm_lock);
                    if (g_master_fd >= 0 && g_lessee_id) drmModeRevokeLease(g_master_fd, g_lessee_id);
                    g_lease_active = 0;
                    g_lessee_id = 0;
                    pthread_mutex_unlock(&g_drm_lock);
                    reclaim_crtc();
                    if (!g_preferred[0]) broadcast_resume();
                }
            } else if (n > 0) {
                handle_msg(i, type, req, pl, len);
            }
        }

        if (pf[0].revents & POLLIN) {
            int c = accept4(srv, NULL, NULL, SOCK_CLOEXEC);
            if (c < 0) continue;
            struct timeval tv; tv.tv_sec = 0; tv.tv_usec = 100000;
            setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

            uint8_t type = 0; uint32_t req = 0; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
            int n = -1;
            struct pollfd cp = { c, POLLIN, 0 };
            if (poll(&cp, 1, 200) > 0) n = kxp_recv(c, &type, &req, pl, &len, NULL);
            if (n <= 0) { close(c); continue; }

            if (type == KXP_HELLO && len >= 9) {
                struct kxp_hello hi; memset(&hi, 0, sizeof(hi));
                memcpy(&hi, pl, len < sizeof(hi) ? len : sizeof(hi));
                char name[32];
                size_t l = hi.name_len < sizeof(name) - 1 ? hi.name_len : sizeof(name) - 1;
                if (l > sizeof(hi.name)) l = sizeof(hi.name);
                memcpy(name, hi.name, l); name[l] = 0;
                if (!name[0]) snprintf(name, sizeof(name), "agent-%d", c);

                int i = agent_add(c, name, hi.caps);
                if (i < 0) {
                    struct kxp_nack nk; memset(&nk, 0, sizeof(nk)); nk.req_id = req; nk.error = KXP_BUSY;
                    (void)kxp_send(c, KXP_NACK, req, &nk, sizeof(nk), -1);
                    close(c);
                    continue;
                }
                shim_log("agent registered: %s (caps=0x%x)", name, hi.caps);
                for (int k = 0; k < MAX_AGENTS; k++) {
                    if (k == i || !g_agents[k].used || k == g_holder) continue;
                    if (strcmp(g_agents[k].name, name) == 0) {
                        shim_log("dedupe: drop %s idx=%d", name, k);
                        agent_drop(k);
                    }
                }
                handle_msg(i, type, req, pl, len);
                if (g_preferred[0] && strcmp(g_preferred, name) == 0) {
                    (void)kxp_send(g_agents[i].fd, KXP_RESUME, 0, NULL, 0, -1);
                }
            } else if (type == KXP_CTL_REVOKE) {
                g_preferred[0] = 0;
                g_sw_active = 0;
                g_sw_stage = 0;
                force_revoke("ctl");
                struct kxp_ack a; memset(&a, 0, sizeof(a)); a.req_id = req; a.status = KXP_OK;
                (void)kxp_send(c, KXP_ACK, req, &a, sizeof(a), -1);
                close(c);
            } else if (type == KXP_CTL_SWITCH && len >= 2) {
                struct kxp_ctl_switch sw; memset(&sw, 0, sizeof(sw));
                memcpy(&sw, pl, len < sizeof(sw) ? len : sizeof(sw));
                char want[32];
                size_t l = sw.name_len < sizeof(want) - 1 ? sw.name_len : sizeof(want) - 1;
                if (l > sizeof(sw.name)) l = sizeof(sw.name);
                memcpy(want, sw.name, l); want[l] = 0;

                if (g_sw_active) {
                    shim_log("ctl switch rejected (switch in progress -> %s): %s", g_sw_target, want);
                    struct kxp_nack nk; memset(&nk, 0, sizeof(nk));
                    nk.req_id = req; nk.error = KXP_BUSY;
                    kxp_setstr(&nk.msg_len, nk.msg, "switch already in progress", sizeof(nk.msg));
                    (void)kxp_send(c, KXP_NACK, req, &nk, sizeof(nk), -1);
                    close(c);
                    continue;
                }
                int ti = agent_index(want);
                if (ti < 0) {
                    shim_log("ctl switch rejected (not registered): %s", want);
                    struct kxp_nack nk; memset(&nk, 0, sizeof(nk));
                    nk.req_id = req; nk.error = KXP_NO_SUCH_BACKEND;
                    kxp_setstr(&nk.msg_len, nk.msg, "target agent not registered", sizeof(nk.msg));
                    (void)kxp_send(c, KXP_NACK, req, &nk, sizeof(nk), -1);
                    close(c);
                    continue;
                }
                if (g_holder == ti) {
                    struct kxp_ack a; memset(&a, 0, sizeof(a)); a.req_id = req; a.status = KXP_OK;
                    (void)kxp_send(c, KXP_ACK, req, &a, sizeof(a), -1);
                    close(c);
                    continue;
                }
                g_agents[ti].invalid = 0; /* 手动选择清除 invalid 标记 */
                if (g_holder >= 0 && g_agents[g_holder].used)
                    snprintf(g_sw_prev, sizeof(g_sw_prev), "%s", g_agents[g_holder].name);
                else
                    g_sw_prev[0] = 0;
                snprintf(g_sw_target, sizeof(g_sw_target), "%s", want);
                snprintf(g_preferred, sizeof(g_preferred), "%s", want);
                unsigned long gto = g_conf.grant_timeout_ms >= 1000 ? (unsigned long)g_conf.grant_timeout_ms : 10000UL;
                g_pref_deadline = now_ms_mono() + gto;
                g_sw_active = 1;
                g_sw_stage = 1;
                g_sw_deadline = now_ms_mono() + gto;
                shim_log("ctl switch -> %s (prev=%s timeout=%lums)", g_preferred, g_sw_prev[0] ? g_sw_prev : "<none>", gto);

                if (g_holder >= 0 && g_holder != ti) force_revoke("switch");

                /* 纯 Pull 协商：发 RESUME 唤醒目标立即发送 LEASE_REQ */
                int rrc = kxp_send(g_agents[ti].fd, KXP_RESUME, 0, NULL, 0, -1);
                if (rrc != 0) {
                    shim_log("ctl switch -> %s: send RESUME failed", want);
                    g_preferred[0] = 0;
                    g_sw_active = 0;
                    g_sw_stage = 0;
                    struct kxp_nack nk; memset(&nk, 0, sizeof(nk));
                    nk.req_id = req; nk.error = KXP_INTERNAL;
                    kxp_setstr(&nk.msg_len, nk.msg, "failed to wake target agent", sizeof(nk.msg));
                    (void)kxp_send(c, KXP_NACK, req, &nk, sizeof(nk), -1);
                } else {
                    struct kxp_ack a; memset(&a, 0, sizeof(a)); a.req_id = req; a.status = KXP_OK;
                    (void)kxp_send(c, KXP_ACK, req, &a, sizeof(a), -1);
                }
                close(c);
            } else if (type == KXP_CTL_STATUS) {
                send_status(c, req);
                close(c);
            } else {
                struct kxp_nack nk; memset(&nk, 0, sizeof(nk)); nk.req_id = req; nk.error = KXP_UNKNOWN_TYPE;
                (void)kxp_send(c, KXP_NACK, req, &nk, sizeof(nk), -1);
                close(c);
            }
        }
    }
}

/* 必须在持有 g_drm_lock 时调用 */
static void setup_panel_locked(int fd) {
    if (!g_conf.loaded) {
        kx_conf_load(&g_conf, conf_path_env());
        shim_log("config: main=%s secondary=%s mode=%s osd=%dms fps=%d",
                 g_conf.main_panel[0] ? g_conf.main_panel : "auto",
                 g_conf.secondary_panel[0] ? g_conf.secondary_panel : "auto",
                 g_conf.panel_mode, g_conf.osd_ms, g_conf.capture_fps);
    }
    drmSetClientCap(fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1);
    drmModeResPtr res = real_getresources(fd);
    if (!res) { shim_log("no res"); return; }

    uint32_t conn = 0;
    int displays = 0;
    for (int i = 0; i < res->count_connectors; i++) {
        drmModeConnectorPtr c = real_getconnector(fd, res->connectors[i]);
        if (!c) continue;
        if (c->connection == DRM_MODE_CONNECTED && c->count_modes > 0) displays++;
        if (!conn && is_our_panel(c)) {
            char name[32]; conn_name(c, name, sizeof(name));
            shim_log("panel matched: %s (id %u)", name, c->connector_id);
            conn = c->connector_id;
        }
        real_freeconnector(c);
    }
    if (!conn) { shim_log("panel not present"); drmModeFreeResources(res); return; }

    /* 行为边界：只有一块可用显示时不提供租约服务 */
    if (displays < 2) {
        shim_log("single display (%d), not offering lease service", displays);
        drmModeFreeResources(res);
        return;
    }
    shim_log("connected displays: %d", displays);

    drmModeConnectorPtr c = real_getconnector(fd, conn);
    if (!c || c->count_modes == 0) {
        shim_log("panel has no modes");
        if (c) real_freeconnector(c);
        drmModeFreeResources(res);
        return;
    }

    uint32_t chosen_idx = 0;
    drmModeModeInfo mode = c->modes[0];
    if (strcmp(g_conf.panel_mode, "auto") != 0) {
        int w = 0, h = 0;
        if (sscanf(g_conf.panel_mode, "%dx%d", &w, &h) == 2) {
            for (int i = 0; i < c->count_modes; i++) {
                if (c->modes[i].hdisplay == (uint32_t)w && c->modes[i].vdisplay == (uint32_t)h) {
                    mode = c->modes[i];
                    chosen_idx = (uint32_t)i;
                    break;
                }
            }
            shim_log("panel_mode=%s -> %ux%u (idx=%u)", g_conf.panel_mode, mode.hdisplay, mode.vdisplay, chosen_idx);
        }
    }
    uint32_t enc_id = c->encoder_id;
    real_freeconnector(c);

    drmModePlaneResPtr pres = real_getplaneresources ? real_getplaneresources(fd) : NULL;
    if (!pres) { shim_log("no plane resources"); drmModeFreeResources(res); return; }

    uint32_t enc_mask = 0;
    if (enc_id) {
        drmModeEncoderPtr e = drmModeGetEncoder(fd, enc_id);
        if (e) { enc_mask = e->possible_crtcs; drmModeFreeEncoder(e); }
    }
    shim_log("encoder=%u possible_crtcs=0x%x", enc_id, enc_mask);

    int used_crtc[32]; memset(used_crtc, 0, sizeof(used_crtc));
    for (int i = 0; i < res->count_connectors; i++) {
        if (res->connectors[i] == conn) continue;
        drmModeConnectorPtr c2 = real_getconnector(fd, res->connectors[i]);
        if (c2 && c2->encoder_id) {
            drmModeEncoderPtr e2 = drmModeGetEncoder(fd, c2->encoder_id);
            if (e2 && e2->crtc_id) {
                for (int ci = 0; ci < res->count_crtcs && ci < 32; ci++)
                    if (res->crtcs[ci] == e2->crtc_id) used_crtc[ci] = 1;
            }
            if (e2) drmModeFreeEncoder(e2);
        }
        if (c2) real_freeconnector(c2);
    }

    uint32_t crtc = 0, plane = 0;
    for (int ci = res->count_crtcs - 1; ci >= 0 && !plane; ci--) {
        if (ci < 32 && used_crtc[ci]) continue;
        if (enc_mask && !(enc_mask & (1u << ci))) continue;
        drmModeCrtcPtr k = real_getcrtc(fd, res->crtcs[ci]);
        int free_crtc = (k && !k->mode_valid);
        if (k) real_freecrtc(k);
        if (!free_crtc) continue;
        for (uint32_t pi = 0; pi < pres->count_planes; pi++) {
            drmModePlanePtr p = drmModeGetPlane(fd, pres->planes[pi]);
            if (p && (p->possible_crtcs & (1u << ci))) { plane = p->plane_id; crtc = res->crtcs[ci]; }
            if (p) drmModeFreePlane(p);
            if (plane) break;
        }
    }
    drmModeFreePlaneResources(pres);
    drmModeFreeResources(res);
    if (!plane) { shim_log("no free crtc/plane"); return; }

    /* 若此前有残留缓冲，先彻底释放 */
    cleanup_panel_locked();
    g_master_fd = fd;

    uint32_t pitch = 0;
    for (int i = 0; i < 2; i++) {
        uint32_t handle = 0; uint64_t size = 0;
        if (drmModeCreateDumbBuffer(fd, mode.hdisplay, mode.vdisplay, 32, 0, &handle, &pitch, &size)) {
            shim_log("dumb %d fail", i);
            cleanup_panel_locked();
            return;
        }
        g_handles[i] = handle;
        uint32_t fbi = 0;
        if (drmModeAddFB(fd, mode.hdisplay, mode.vdisplay, 24, 32, pitch, handle, &fbi)) {
            shim_log("addfb %d fail", i);
            cleanup_panel_locked();
            return;
        }
        g_fbids[i] = fbi;
        uint64_t off = 0;
        size_t msz = (size_t)pitch * mode.vdisplay;
        void *map = NULL;
        if (drmModeMapDumbBuffer(fd, handle, &off) != 0 ||
            (map = mmap(NULL, msz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)off)) == MAP_FAILED) {
            shim_log("map %d fail errno=%d", i, errno);
            cleanup_panel_locked();
            return;
        }
        g_maps[i] = (unsigned char *)map;
        g_map_sizes[i] = msz;
        memset(map, 0, msz);
        shim_log("buffer %d: fb=%u pitch=%u", i, fbi, pitch);
    }

    g_crtc_id = crtc;
    g_conn_id = conn;
    g_plane = plane;
    g_mode = mode;
    g_mode_index = chosen_idx;
    g_w = mode.hdisplay;
    g_h = mode.vdisplay;
    g_pitch = pitch;
    g_front = 0;

    int rc = drmModeSetCrtc(fd, crtc, g_fbids[0], 0, 0, &conn, 1, &mode);
    shim_log("master setcrtc rc=%d crtc=%u plane=%u fb=%u %dx%d", rc, crtc, plane, g_fbids[0], mode.hdisplay, mode.vdisplay);
    if (rc != 0) {
        cleanup_panel_locked();
        return;
    }

    if (!g_render_started) {
        g_render_on = 1;
        pthread_t th;
        if (pthread_create(&th, NULL, render_thread, NULL) == 0) {
            pthread_detach(th);
            g_render_started = 1;
        }
    }
    shim_log("hide plane %u", plane);
    if (!g_server_started) {
        pthread_t lt;
        if (pthread_create(&lt, NULL, lease_server, NULL) == 0) {
            pthread_detach(lt);
            g_server_started = 1;
        }
    }
}

drmModePlaneResPtr drmModeGetPlaneResources(int fd) {
    init_once();
    if (!real_getplaneresources) return NULL;
    drmModePlaneResPtr r = real_getplaneresources(fd);
    pthread_mutex_lock(&g_drm_lock);
    uint32_t hidden = (!g_disabled) ? g_plane : 0;
    pthread_mutex_unlock(&g_drm_lock);
    if (!r || !hidden) return r;
    for (uint32_t i = 0; i < r->count_planes; i++) {
        if (r->planes[i] == hidden) {
            shim_log("hide plane %u from Kodi", hidden);
            memmove(&r->planes[i], &r->planes[i + 1], (size_t)(r->count_planes - i - 1) * sizeof(uint32_t));
            r->count_planes--;
            i--;
        }
    }
    return r;
}

drmModeResPtr drmModeGetResources(int fd) {
    init_once();
    if (g_disabled) return real_getresources(fd);
    pthread_mutex_lock(&g_drm_lock);
    if (!g_inited) {
        g_inited = 1;
        g_master_fd = fd;
        real_setmaster(fd);
        setup_panel_locked(fd);
    }
    pthread_mutex_unlock(&g_drm_lock);

    drmModeResPtr r = real_getresources(fd);
    if (!r) return r;
    for (int i = 0; i < r->count_connectors; i++) {
        drmModeConnectorPtr c = real_getconnector(fd, r->connectors[i]);
        if (should_hide_connector(c)) {
            memmove(&r->connectors[i], &r->connectors[i + 1], (size_t)(r->count_connectors - i - 1) * sizeof(uint32_t));
            r->count_connectors--;
            i--;
        }
        if (c) real_freeconnector(c);
    }
    return r;
}
