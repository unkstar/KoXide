// libpanelhook v7 —— master 亲自点亮面板，再把 lease + dmabuf 交给 panel-server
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

static drmModeResPtr (*real_getresources)(int);
static drmModeConnectorPtr (*real_getconnector)(int, uint32_t);
static void (*real_freeconnector)(drmModeConnectorPtr);
static drmModeCrtcPtr (*real_getcrtc)(int, uint32_t);
static void (*real_freecrtc)(drmModeCrtcPtr);
static int (*real_setmaster)(int);
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int render_on = 0;
static unsigned char *g_fb = NULL;
static uint32_t g_w = 0, g_h = 0, g_pitch = 0;
static uint32_t g_plane = 0;
static uint32_t g_conn_id = 0;
static drmModeModeInfo g_mode;
static volatile int g_lease_active = 0;
static uint32_t g_lessee_id = 0;
static int g_master_fd = -1;
static uint32_t g_crtc_id = 0;
static uint32_t g_fbids[2] = {0, 0};
static unsigned char *g_maps[2] = {NULL, NULL};
static volatile int g_front = 0;
static int inited = 0;
static int g_disabled = 0;
static struct koxide_conf g_conf;
static int g_conn = -1;
static uint32_t g_lease_seq = 1;
static int g_server_started = 0;
static volatile uint32_t g_client_frame = 0;
static volatile uint32_t g_pause_frame = 0;

static void check_panel_owner(void);
static void setup_panel(int fd);
static void force_revoke(const char *why);
static void hotplug_poll(void);
static void shim_log(const char *fmt, ...) {
    FILE *f = fopen("/var/log/kodi-panel-shim.log", "a"); if (!f) return;
    va_list ap; va_start(ap, fmt);
    fprintf(f, "[%ld] ", (long)time(NULL)); vfprintf(f, fmt, ap); fprintf(f, "\n");
    va_end(ap); fclose(f);
}
static void init_once(void) {
    if (real_getresources) return;
    if (access("/etc/koxide/panel.conf", F_OK) != 0) {
        g_disabled = 1;
        shim_log("no config (/etc/koxide/panel.conf), not taking over");
    }
    if (access("/run/koxide/disabled", F_OK) == 0) {
        g_disabled = 1;
        shim_log("shim disabled by /run/koxide/disabled");
    }
    real_getresources  = dlsym(RTLD_NEXT, "drmModeGetResources");
    real_getconnector  = dlsym(RTLD_NEXT, "drmModeGetConnector");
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
    default: break;
    }
    snprintf(out, cap, "%s-%u", t, c->connector_type_id);
}

static int is_our_panel(int fd, drmModeConnectorPtr c) {
    (void)fd;
    if (!c || c->connection != DRM_MODE_CONNECTED || c->count_modes == 0) return 0;
    if (c->connector_type != DRM_MODE_CONNECTOR_HDMIA) return 0;  /* 小屏在 HDMI，电视在 DP */
    if (g_conf.secondary_panel[0]) {
        char name[32];
        conn_name(c, name, sizeof(name));
        if (strcmp(name, g_conf.secondary_panel) != 0) return 0;
        shim_log("panel matched config: %s (id %u)", name, c->connector_id);
        return 1;
    }
    shim_log("panel candidate: HDMI connector %u", c->connector_id);
    return 1;
}

static int connect_panel(void) {
    const char *path = getenv("PANEL_SHIM_SOCK"); if (!path) path = "/opt/panel/panel.sock";
    int s = socket(AF_UNIX, SOCK_STREAM, 0); if (s < 0) return -1;
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof(sa.sun_path)-1);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) { close(s); return -1; }
    return s;
}
static int send_two(int sock, int fd1, int fd2, uint32_t *ids, int nids) {
    struct msghdr msg; memset(&msg, 0, sizeof(msg));
    char cbuf[CMSG_SPACE(2*sizeof(int))]; memset(cbuf, 0, sizeof(cbuf));
    struct iovec io = { .iov_base = ids, .iov_len = (size_t)nids*sizeof(uint32_t) };
    msg.msg_iov = &io; msg.msg_iovlen = 1;
    msg.msg_control = cbuf; msg.msg_controllen = sizeof(cbuf);
    struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
    cm->cmsg_level = SOL_SOCKET; cm->cmsg_type = SCM_RIGHTS; cm->cmsg_len = CMSG_LEN(2*sizeof(int));
    int fds[2] = { fd1, fd2 };
    memcpy(CMSG_DATA(cm), fds, 2*sizeof(int));
    return (int)sendmsg(sock, &msg, 0);
}
static void put_px(int x, int y, unsigned char r, unsigned char g, unsigned char b) {
    unsigned char *p = g_fb + (size_t)y * g_pitch + (size_t)x * 4;
    p[0] = b; p[1] = g; p[2] = r; p[3] = 255;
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
static void blit_pm5544(unsigned char *fb, int W, int H) {
    if (!g_pm_rgb) return;
    double sx = (double)W / g_pm_w, sy = (double)H / g_pm_h;
    double s = sx < sy ? sx : sy;
    int dw = (int)(g_pm_w * s), dh = (int)(g_pm_h * s);
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    int ox = (W - dw) / 2, oy = (H - dh) / 2;
    for (int y = 0; y < H; y++) {
        unsigned char *row = fb + (size_t)y * g_pitch;
        memset(row, 0, (size_t)W * 4);
    }
    for (int y = 0; y < dh; y++) {
        int syi = (int)(y / s);
        if (syi >= g_pm_h) syi = g_pm_h - 1;
        const unsigned char *src = g_pm_rgb + (size_t)syi * g_pm_w * 3;
        unsigned char *row = fb + (size_t)(oy + y) * g_pitch;
        for (int x = 0; x < dw; x++) {
            int sxi = (int)(x / s);
            if (sxi >= g_pm_w) sxi = g_pm_w - 1;
            const unsigned char *sp = src + (size_t)sxi * 3;
            unsigned char *px = row + (size_t)(ox + x) * 4;
            px[0] = sp[2]; px[1] = sp[1]; px[2] = sp[0]; px[3] = 255;
        }
    }
}

/* ---- 5x7 位图字体（仅 ASCII 大写/数字/少量符号） ---- */
static const unsigned char g_font[][7] = {
/* space */ {0,0,0,0,0,0,0},
/* ! */ {0x04,0x04,0x04,0x04,0x00,0x04,0x00},
/* 0-9 */
{0x0E,0x11,0x13,0x15,0x19,0x11,0x0E},{0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},
{0x0E,0x11,0x01,0x02,0x04,0x08,0x1F},{0x1F,0x02,0x04,0x02,0x01,0x11,0x0E},
{0x02,0x06,0x0A,0x12,0x1F,0x02,0x02},{0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
{0x06,0x08,0x10,0x1E,0x11,0x11,0x0E},{0x1F,0x01,0x02,0x04,0x08,0x08,0x08},
{0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E},{0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C},
/* : */ {0,0x04,0x00,0x00,0x00,0x04,0x00},
/* A-Z */ {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11},{0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E},
{0x0E,0x11,0x10,0x10,0x10,0x11,0x0E},{0x1E,0x11,0x11,0x11,0x11,0x11,0x1E},
{0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F},{0x1F,0x10,0x10,0x1E,0x10,0x10,0x10},
{0x0E,0x11,0x10,0x17,0x11,0x11,0x0F},{0x11,0x11,0x11,0x1F,0x11,0x11,0x11},
{0x0E,0x04,0x04,0x04,0x04,0x04,0x0E},{0x07,0x02,0x02,0x02,0x02,0x12,0x0C},
{0x11,0x12,0x14,0x18,0x14,0x12,0x11},{0x10,0x10,0x10,0x10,0x10,0x10,0x1F},
{0x11,0x1B,0x15,0x15,0x11,0x11,0x11},{0x11,0x19,0x15,0x13,0x11,0x11,0x11},
{0x0E,0x11,0x11,0x11,0x11,0x11,0x0E},{0x1E,0x11,0x11,0x1E,0x10,0x10,0x10},
{0x0E,0x11,0x11,0x11,0x15,0x12,0x0D},{0x1E,0x11,0x11,0x1E,0x14,0x12,0x11},
{0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E},{0x1F,0x04,0x04,0x04,0x04,0x04,0x04},
{0x11,0x11,0x11,0x11,0x11,0x11,0x0E},{0x11,0x11,0x11,0x11,0x11,0x0A,0x04},
{0x11,0x11,0x11,0x15,0x15,0x15,0x0A},{0x11,0x11,0x0A,0x04,0x0A,0x11,0x11},
{0x11,0x11,0x0A,0x04,0x04,0x04,0x04},{0x1F,0x01,0x02,0x04,0x08,0x10,0x1F},
/* - */ {0,0,0,0x1F,0,0,0},
};

static int font_index(char c) {
    if (c == ' ') return 0;
    if (c == '!') return 1;
    if (c >= '0' && c <= '9') return 2 + (c - '0');
    if (c == ':') return 12;
    if (c >= 'A' && c <= 'Z') return 13 + (c - 'A');
    if (c == '-') return 39;
    if (c >= 'a' && c <= 'z') return font_index((char)(c - 32));
    return 0;
}

static void draw_text(int x0, int y0, int scale, const char *text, unsigned char r, unsigned char g, unsigned char b) {
    unsigned char *fb = g_maps[1 - g_front];
    if (!fb) return;
    int cx = x0;
    for (const char *p = text; *p; p++) {
        int idx = font_index(*p);
        for (int row = 0; row < 7; row++) {
            unsigned char bits = g_font[idx][row];
            for (int col = 0; col < 5; col++) {
                if (!(bits & (0x10 >> col))) continue;
                for (int sy = 0; sy < scale; sy++)
                    for (int sx = 0; sx < scale; sx++) {
                        int x = cx + col * scale + sx, y = y0 + row * scale + sy;
                        if (x < 0 || y < 0 || x >= (int)g_w || y >= (int)g_h) continue;
                        unsigned char *px = fb + (size_t)y * g_pitch + (size_t)x * 4;
                        px[0] = b; px[1] = g; px[2] = r; px[3] = 255;
                    }
            }
        }
        cx += 6 * scale;
    }
}

/* ---- PM5544 待机画面 ---- */
static void draw_standby(void) {
    load_pm5544();
    if (g_pm_rgb) {
        unsigned char *buf = g_maps[1 - g_front];
        if (buf) {
            blit_pm5544(buf, (int)g_w, (int)g_h);
            /* 台标位：圆球上方的黑条中央 */
            {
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
                int text_w = (7 * 6 - 1) * scale;
                int tx = ox + dw / 2 - text_w / 2;
                int ty = oy + (int)(dh * 0.128) - (7 * scale) / 2;
                draw_text(tx, ty, scale, "STANDBY", 255, 255, 255);
            }
            if (drmModePageFlip(g_master_fd, g_crtc_id, g_fbids[1 - g_front], 0, NULL) == 0)
                g_front = 1 - g_front;
            return;
        }
    }
    int back = 1 - g_front;
    unsigned char *fb = g_maps[back];
    if (!fb) return;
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
    /* 彩条 */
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
    /* 灰阶 */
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
    /* 中央圆 */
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
    draw_text((W - 14 * 6 * scale) / 2, H - 12 * scale, scale, "INPUT: STANDBY", 255, 255, 255);
    if (g_master_fd >= 0 && drmModePageFlip(g_master_fd, g_crtc_id, g_fbids[back], 0, NULL) == 0)
        g_front = back;
}

static void draw_bars(void) {
    static const unsigned char bands[8][3] = {{255,0,0},{0,255,0},{0,0,255},{255,255,0},{0,255,255},{255,0,255},{255,255,255},{40,40,40}};
    int back = 1 - g_front;
    unsigned char *fb = g_maps[back];
    if (!fb) return;
    uint32_t bh = g_h / 8; if (!bh) bh = 1;
    for (uint32_t y = 0; y < g_h; y++) {
        int bi = (int)(y / bh); if (bi > 7) bi = 7;
        unsigned char *row = fb + (size_t)y * g_pitch;
        for (uint32_t x = 0; x < g_w; x++) {
            unsigned char *p = row + (size_t)x * 4;
            p[0] = bands[bi][2]; p[1] = bands[bi][1]; p[2] = bands[bi][0]; p[3] = 255;
        }
    }
    if (g_master_fd >= 0 && drmModePageFlip(g_master_fd, g_crtc_id, g_fbids[back], 0, NULL) == 0)
        g_front = back;
}


static void hotplug_poll(void) {
    static time_t last = 0;
    time_t now = time(NULL);
    if (now - last < 2) return;
    last = now;
    if (g_master_fd < 0) return;
    if (g_conn_id) {
        drmModeConnectorPtr c = real_getconnector(g_master_fd, g_conn_id);
        int ok = c && c->connection == DRM_MODE_CONNECTED && c->count_modes > 0;
        if (c) real_freeconnector(c);
        if (!ok) {
            shim_log("hotplug: panel gone");
            if (g_lease_active) force_revoke("panel-gone");
            g_conn_id = 0; g_crtc_id = 0; g_plane = 0;
        }
    } else {
        shim_log("hotplug: panel back, re-setup");
        setup_panel(g_master_fd);
    }
}

static void *render_thread(void *arg) {
    (void)arg;
    size_t fsz = (size_t)g_w * g_h * 4;
    const char *pipe_path = "/opt/panel/frame.pipe";
    int fd = -1;
    int standby = 0;
    for (;;) {
        if (!render_on) break;
        if (fd < 0) fd = open(pipe_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            if (g_lease_active) standby = 0;
            else if (!standby) { draw_standby(); standby = 1; }
            hotplug_poll();
            usleep(200000);
            continue;
        }
        struct pollfd pf = { fd, POLLIN, 0 };
        int pr = poll(&pf, 1, 200);
        if (pr == 0) {
            if (g_lease_active) standby = 0;
            else if (!standby) { draw_standby(); standby = 1; }
            hotplug_poll();
            continue;
        }
        if (pr < 0) { usleep(100000); continue; }
        if (pf.revents & (POLLHUP | POLLERR)) { close(fd); fd = -1; continue; }
        if (g_lease_active) {
            char tmp[8192];
            while (read(fd, tmp, sizeof(tmp)) > 0) { }
            standby = 0;
            continue;
        }
        int back = 1 - g_front;
        unsigned char *dst = g_maps[back];
        if (!dst) { usleep(100000); continue; }
        size_t off = 0;
        while (off < fsz) {
            ssize_t n = read(fd, dst + off, fsz - off);
            if (n > 0) { off += (size_t)n; continue; }
            if (n == 0) break;
            if (errno == EAGAIN || errno == EWOULDBLOCK) { usleep(2000); continue; }
            if (errno == EINTR) continue;
            break;
        }
        if (off == fsz) {
            if (drmModePageFlip(g_master_fd, g_crtc_id, g_fbids[back], 0, NULL) == 0) g_front = back;
            standby = 0;
        }
    }
    if (fd >= 0) close(fd);
    return NULL;
}



/* ---- DRM lease 服务：二进制协议 v1，多 agent 注册 + 切换 ---- */
#define MAX_AGENTS 8
struct agent { int fd; char name[32]; int used; int reg; int miss; unsigned long last_ok; };
static void agent_drop(int i);
static void agent_drop_by_name(const char *name, int keep);
static struct agent g_agents[MAX_AGENTS];
static int g_holder = -1;
static char g_preferred[32];
static unsigned long g_pref_deadline;

static void reclaim_crtc(void) {
    if (g_master_fd < 0 || !g_crtc_id) return;
    int rc = drmModeSetCrtc(g_master_fd, g_crtc_id, g_fbids[g_front], 0, 0, &g_conn_id, 1, &g_mode);
    shim_log("reclaim setcrtc rc=%d errno=%d", rc, errno);
}

static void send_panel_info(int c, uint32_t req) {
    uint8_t buf[KXP_MAX_PAYLOAD]; memset(buf, 0, sizeof(buf));
    struct kxp_panel_info *pi = (struct kxp_panel_info *)buf;
    pi->panel_id = 0; pi->w = (uint16_t)g_mode.hdisplay; pi->h = (uint16_t)g_mode.vdisplay;
    uint8_t *q = buf + sizeof(*pi); uint16_t n = 0;
    drmModeConnectorPtr cn = real_getconnector(g_master_fd, g_conn_id);
    if (cn) {
        for (int i = 0; i < cn->count_modes && n < 32; i++) {
            struct { uint16_t w, h, r; } m;
            m.w = (uint16_t)cn->modes[i].hdisplay; m.h = (uint16_t)cn->modes[i].vdisplay; m.r = cn->modes[i].vrefresh;
            memcpy(q, &m, sizeof(m)); q += sizeof(m); n++;
        }
        real_freeconnector(cn);
    }
    pi->mode_count = n;
    kxp_send(c, KXP_PANEL_INFO, req, buf, (uint32_t)(q - buf), -1);
}

static unsigned long now_ms_local_shim(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static void agent_reap(void) {
    static unsigned long last = 0;
    unsigned long now = now_ms_local_shim();
    if (last == 0) last = now;
    if (now - last < 3000) return;
    last = now;
    for (int i = 0; i < MAX_AGENTS; i++) {
        if (!g_agents[i].used) continue;
        if (i == g_holder) continue;
        if (g_agents[i].last_ok && now - g_agents[i].last_ok < 5000) g_agents[i].miss = 0;
        if (0) {   /* 不再按 PING 超时清理：连接断开才移除 */
            shim_log("agent %s 连续 3 次无 PONG，清理", g_agents[i].name);
            agent_drop(i);
            continue;
        }
        g_agents[i].miss++;
        kxp_send(g_agents[i].fd, KXP_PING, 0, NULL, 0, -1);
    }
}

static void agent_drop(int i) {
    if (i < 0 || i >= MAX_AGENTS) return;
    if (g_agents[i].used) { close(g_agents[i].fd); g_agents[i].used = 0; g_agents[i].fd = -1; g_agents[i].name[0] = 0; }
    if (g_holder == i) g_holder = -1;
}

static int agent_index(const char *name) {
    for (int i = 0; i < MAX_AGENTS; i++)
        if (g_agents[i].used && !strcmp(g_agents[i].name, name)) return i;
    return -1;
}

static void agent_drop_by_name(const char *name, int keep) {
    for (int i = 0; i < MAX_AGENTS; i++) {
        if (!g_agents[i].used || i == keep || i == g_holder) continue;  /* 不丢弃当前持有者 */
        if (strcmp(g_agents[i].name, name) != 0) continue;
        shim_log("dedupe agent %s (replacing old connection)", name);
        if (g_holder == i) { g_lease_active = 0; g_holder = -1; reclaim_crtc(); }
        agent_drop(i);
    }
}

static int agent_add(int fd, const char *name) {
    for (int i = 0; i < MAX_AGENTS; i++) {
        if (!g_agents[i].used) {
            g_agents[i].fd = fd; g_agents[i].used = 1;
            snprintf(g_agents[i].name, sizeof(g_agents[i].name), "%s", name);
            return i;
        }
    }
    return -1;
}

static void force_revoke(const char *why) {
    if (!g_lease_active) return;
    int h = g_holder;
    if (h >= 0 && g_agents[h].used) {
        struct kxp_pause_req pr; memset(&pr, 0, sizeof(pr)); pr.timeout_ms = 3000;
        kxp_send(g_agents[h].fd, KXP_PAUSE_REQ, 0, &pr, sizeof(pr), -1);
        struct timespec t0, now; clock_gettime(CLOCK_MONOTONIC, &t0);
        for (;;) {
            clock_gettime(CLOCK_MONOTONIC, &now);
            long ms = (now.tv_sec - t0.tv_sec) * 1000 + (now.tv_nsec - t0.tv_nsec) / 1000000;
            if (ms > 3000) break;
            uint8_t type; uint32_t req; uint8_t pl[256]; uint32_t len = sizeof(pl);
            int n = kxp_recv(g_agents[h].fd, &type, &req, pl, &len, NULL);
            if (n == 0) break;
            if (n < 0) { usleep(5000); continue; }
            if (type == KXP_PAUSE_ACK) break;
            if (type == KXP_PING) kxp_send(g_agents[h].fd, KXP_PONG, req, NULL, 0, -1);
        }
    }
    int rc = drmModeRevokeLease(g_master_fd, g_lessee_id);
    shim_log("revoke lease id=%u rc=%d (%s)", g_lessee_id, rc, why);
    g_lease_active = 0; g_lessee_id = 0;
    reclaim_crtc();
    if (h >= 0 && g_agents[h].used) {
        struct kxp_revoke rv; memset(&rv, 0, sizeof(rv)); rv.reason = 1;
        kxp_send(g_agents[h].fd, KXP_LEASE_REVOKE, 0, &rv, sizeof(rv), -1);
    }
    g_holder = -1;
}

static void broadcast_resume(void) {
    for (int k = 0; k < MAX_AGENTS; k++) {
        if (!g_agents[k].used) continue;
        kxp_send(g_agents[k].fd, KXP_RESUME, 0, NULL, 0, -1);
        shim_log("broadcast RESUME to %s", g_agents[k].name);
    }
}

static void grant_to(int i, uint32_t req) {
    if (i < 0 || !g_agents[i].used || !g_conn_id || g_lease_active) return;
    send_panel_info(g_agents[i].fd, req);
    uint32_t objs[3] = { g_crtc_id, g_conn_id, g_plane };
    struct drm_mode_create_lease cl; memset(&cl, 0, sizeof(cl));
    cl.object_ids = (uint64_t)(uintptr_t)objs; cl.object_count = 3; cl.flags = 0;
    int rc = ioctl(g_master_fd, DRM_IOCTL_MODE_CREATE_LEASE, &cl);
    shim_log("create_lease rc=%d errno=%d lessee=%u", rc, errno, cl.lessee_id);
    if (rc < 0) {
        struct kxp_nack n; memset(&n, 0, sizeof(n)); n.req_id = req; n.error = KXP_INTERNAL;
        kxp_send(g_agents[i].fd, KXP_NACK, req, &n, sizeof(n), -1);
        return;
    }
    struct kxp_lease_grant g; memset(&g, 0, sizeof(g));
    g.conn_id = g_conn_id; g.crtc_id = g_crtc_id; g.plane_id = g_plane;
    g.lease_seq = g_lease_seq++; g.mode_index = 0;
    kxp_send(g_agents[i].fd, KXP_LEASE_GRANT, req, &g, sizeof(g), (int)cl.fd);
    close((int)cl.fd);
    g_lessee_id = cl.lessee_id; g_lease_active = 1; g_holder = i;
    g_preferred[0] = 0;
    shim_log("lease granted seq=%u to %s", g.lease_seq, g_agents[i].name);
    /* broadcast background: 让其他源进入后台，等待 RESUME 再申请 */
    for (int k = 0; k < MAX_AGENTS; k++) {
        if (!g_agents[k].used || k == i) continue;
        struct kxp_pause_req pr; memset(&pr, 0, sizeof(pr)); pr.timeout_ms = 0;
        kxp_send(g_agents[k].fd, KXP_PAUSE_REQ, 0, &pr, sizeof(pr), -1);
        shim_log("broadcast background to %s", g_agents[k].name);
    }
}

static void send_status(int c, uint32_t req) {
    uint8_t buf[KXP_MAX_PAYLOAD]; memset(buf, 0, sizeof(buf));
    struct kxp_status2 *st = (struct kxp_status2 *)buf;
    st->panel_id = 0; st->connected = g_conn_id ? 1 : 0;
    st->conn_id = g_conn_id; st->crtc_id = g_crtc_id;
    st->mode_w = g_mode.hdisplay; st->mode_h = g_mode.vdisplay;
    st->lease_active = (uint32_t)g_lease_active;
    st->lease_seq = g_lease_seq - 1;
    st->frame_seq = g_client_frame;
    if (g_holder >= 0 && g_agents[g_holder].used) {
        st->holder_len = (uint8_t)strlen(g_agents[g_holder].name);
        memcpy(st->holder, g_agents[g_holder].name, st->holder_len);
        struct ucred cr; socklen_t cl = sizeof(cr);
        if (getsockopt(g_agents[g_holder].fd, SOL_SOCKET, SO_PEERCRED, &cr, &cl) == 0) st->client_pid = (uint32_t)cr.pid;
    }
    uint16_t n = 0;
    for (int i = 0; i < MAX_AGENTS && n < 8; i++) {
        if (!g_agents[i].used) continue;
        st->agent_len[n] = (uint8_t)strlen(g_agents[i].name);
        memcpy(st->agents[n], g_agents[i].name, st->agent_len[n]);
        n++;
    }
    st->agent_count = n;
    kxp_send(c, KXP_STATE, req, st, sizeof(*st), -1);
}

static void handle_msg(int i, uint8_t type, uint32_t req, uint8_t *pl, uint32_t len) {
    int fd = (i >= 0 && i < MAX_AGENTS && g_agents[i].used) ? g_agents[i].fd : -1;
    switch (type) {
    case KXP_HELLO: {
        struct kxp_hello_ack a; memset(&a, 0, sizeof(a));
        a.ver = KXP_VERSION;
        a.caps = KXP_CAP_SESSION_PRESERVING | KXP_CAP_TOUCH | KXP_CAP_HOT_SWITCH;
        kxp_setstr(&a.backend_len, a.backend, "koxide-shim", sizeof(a.backend));
        a.session_preserving = 1;
        if (fd >= 0) kxp_send(fd, KXP_HELLO_ACK, req, &a, sizeof(a), -1);
        break;
    }
    case KXP_LEASE_REQ:
        if (fd < 0) break;
        if (g_preferred[0] && agent_index(g_preferred) < 0 && now_ms_local_shim() > g_pref_deadline) {
            shim_log("preferred %s 超时未注册，清除", g_preferred);
            g_preferred[0] = 0;
        }
        if (!g_conn_id) {
            struct kxp_nack n; memset(&n, 0, sizeof(n)); n.req_id = req; n.error = KXP_NO_PANEL;
            kxp_send(fd, KXP_NACK, req, &n, sizeof(n), -1);
            break;
        }
        if (g_lease_active) {
            if (g_preferred[0] && !strcmp(g_preferred, g_agents[i].name)) {
                shim_log("switch: revoking holder for %s", g_agents[i].name);
                force_revoke("switch");
            } else {
                struct kxp_nack n; memset(&n, 0, sizeof(n)); n.req_id = req; n.error = KXP_BUSY;
                kxp_send(fd, KXP_NACK, req, &n, sizeof(n), -1);
                break;
            }
        } else if (g_preferred[0] && strcmp(g_preferred, g_agents[i].name) != 0) {
            struct kxp_nack n; memset(&n, 0, sizeof(n)); n.req_id = req; n.error = KXP_BUSY;
            kxp_send(fd, KXP_NACK, req, &n, sizeof(n), -1);
            break;
        }
        grant_to(i, req);
        break;
    case KXP_FIRST_FRAME: { struct kxp_first *f = (void *)pl; g_client_frame = f->frame_seq; shim_log("first frame seq=%u", f->frame_seq); break; }
    case KXP_PAUSE_ACK: break;
    case KXP_LEASE_RELEASE: shim_log("client released lease"); force_revoke("release"); break;
    case KXP_PING: if (fd >= 0) kxp_send(fd, KXP_PONG, req, NULL, 0, -1); break;
    default: if (fd >= 0) { struct kxp_nack n; memset(&n, 0, sizeof(n)); n.req_id = req; n.error = KXP_UNKNOWN_TYPE; kxp_send(fd, KXP_NACK, req, &n, sizeof(n), -1); }
    }
}

static void *lease_server(void *arg) {
    (void)arg;
    const char *path = KXP_SOCK_PATH;
    unlink(path);
    int srv = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (srv < 0) { shim_log("lease socket fail errno=%d", errno); return NULL; }
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof(sa.sun_path) - 1);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) { shim_log("lease bind fail errno=%d", errno); close(srv); return NULL; }
    chmod(path, 0660);
    {
        struct group *gr = getgrnam("koxide");
        if (gr) { if (chown(path, 0, gr->gr_gid) == 0) shim_log("socket group: koxide"); }
        else shim_log("group koxide missing, socket owned by root:root");
    }
    if (listen(srv, 128) < 0) { shim_log("lease listen fail errno=%d", errno); close(srv); return NULL; }
    for (int i = 0; i < MAX_AGENTS; i++) { g_agents[i].fd = -1; g_agents[i].used = 0; }
    shim_log("lease server v1 on %s", path);
    for (;;) {
        struct pollfd pf[MAX_AGENTS + 1];
        int idx[MAX_AGENTS + 1];
        pf[0].fd = srv; pf[0].events = POLLIN; pf[0].revents = 0;
        int np = 1;
        for (int i = 0; i < MAX_AGENTS; i++) {
            if (!g_agents[i].used) continue;
            pf[np].fd = g_agents[i].fd; pf[np].events = POLLIN; pf[np].revents = 0;
            idx[np] = i; np++;
        }
        static unsigned long last_hb = 0;
        { struct timespec hb; clock_gettime(CLOCK_MONOTONIC, &hb);
          unsigned long nowms = (unsigned long)(hb.tv_sec * 1000 + hb.tv_nsec / 1000000);
          if (last_hb == 0) last_hb = nowms;
          if (nowms - last_hb > 60000) { last_hb = nowms;
            int used = 0; for (int q = 0; q < MAX_AGENTS; q++) if (g_agents[q].used) used++;
            shim_log("loop alive: agents=%d holder=%d active=%d", used, g_holder, g_lease_active); } }
        agent_reap();
        int pr = poll(pf, (nfds_t)np, 200);
        if (pr < 0) { if (errno == EINTR) continue; usleep(100000); continue; }
        for (int k = 1; k < np; k++) {
            if (!(pf[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            int i = idx[k];
            uint8_t type; uint32_t req; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
            int n = kxp_recv(g_agents[i].fd, &type, &req, pl, &len, NULL);
            if (n == 0) { shim_log("agent %s gone", g_agents[i].name); if (g_holder == i) { g_lease_active = 0; reclaim_crtc(); if (!g_preferred[0]) broadcast_resume(); } agent_drop(i); }
            else if (n > 0) handle_msg(i, type, req, pl, len);
        }
        if (pf[0].revents & POLLIN) {
            int c = accept(srv, NULL, NULL);
            if (c < 0) continue;
            struct timeval tv; tv.tv_sec = 0; tv.tv_usec = 100000;
            setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            uint8_t type = 0; uint32_t req = 0; uint8_t pl[KXP_MAX_PAYLOAD]; uint32_t len = sizeof(pl);
            int n = -1;
            for (int t = 0; t < 20 && n < 0; t++) { n = kxp_recv(c, &type, &req, pl, &len, NULL); if (n < 0) usleep(10000); }
            if (n <= 0) { close(c); continue; }
            if (type == KXP_HELLO) {
                struct kxp_hello *hi = (void *)pl;
                char name[32]; size_t l = hi->name_len < sizeof(name) - 1 ? hi->name_len : sizeof(name) - 1;
                memcpy(name, hi->name, l); name[l] = 0;
                int i = agent_add(c, name);
                if (i < 0) { close(c); continue; }
                shim_log("agent registered: %s", name);

                for (int k = 0; k < MAX_AGENTS; k++) {
                    if (k == i || !g_agents[k].used || k == g_holder) continue;
                    if (strcmp(g_agents[k].name, name) == 0) {
                        shim_log("dedupe: drop %s idx=%d", name, k);
                        agent_drop(k);
                    }
                }
                handle_msg(i, type, req, pl, len);
            } else if (type == KXP_CTL_REVOKE) {
                force_revoke("ctl"); close(c);
            } else if (type == KXP_CTL_SWITCH) {
                struct kxp_ctl_switch *sw = (void *)pl;
                char want[32];
                size_t l = sw->name_len < sizeof(want) - 1 ? sw->name_len : sizeof(want) - 1;
                memcpy(want, sw->name, l); want[l] = 0;
                if (agent_index(want) < 0) {
                    shim_log("target not registered yet, queueing switch: %s", want);
                    memcpy(g_preferred, want, l); g_preferred[l] = 0;
                    g_pref_deadline = now_ms_local_shim() + 15000;
                    if (g_lease_active && g_holder >= 0) force_revoke("switch");
                    struct kxp_ack qa; memset(&qa, 0, sizeof(qa)); qa.req_id = req; qa.status = KXP_OK;
                    kxp_send(c, KXP_ACK, req, &qa, sizeof(qa), -1);
                    close(c);
                    continue;
                }
                memcpy(g_preferred, want, l); g_preferred[l] = 0;
                g_pref_deadline = now_ms_local_shim() + 15000;
                int ti = agent_index(want);
                shim_log("ctl switch -> %s", g_preferred);
                if (g_lease_active && g_holder >= 0 && strcmp(g_agents[g_holder].name, g_preferred) != 0) force_revoke("switch");
                if (ti >= 0) {
                    kxp_send(g_agents[ti].fd, KXP_RESUME, 0, NULL, 0, -1);
                    /* 主动交付：垫片已收回租约，直接把 lease 推给目标，不需要对端再申请 */
                    if (!g_lease_active || g_holder != ti) grant_to(ti, req);
                    shim_log("handoff: lease pushed to %s", want);
                }
                struct kxp_ack a; memset(&a, 0, sizeof(a)); a.req_id = req; a.status = KXP_OK;
                kxp_send(c, KXP_ACK, req, &a, sizeof(a), -1);
                close(c);
            } else if (type == KXP_CTL_STATUS) {
                send_status(c, req); close(c);
            } else {
                close(c);
            }
        }
    }
}



/* 自检：确认我们的 CRTC 仍然绑定在面板 connector 上；被 Kodi 抢占就重新 SetCrtc */
static void check_panel_owner(void) {
    if (g_lease_active || g_master_fd < 0 || !g_conn_id) return;
    drmModeConnectorPtr c = real_getconnector(g_master_fd, g_conn_id);
    if (!c) return;
    uint32_t enc = c->encoder_id;
    real_freeconnector(c);
    if (!enc) { shim_log("panel has no encoder, retake"); goto retake; }
    drmModeEncoderPtr e = drmModeGetEncoder(g_master_fd, enc);
    if (!e) return;
    uint32_t crtc = e->crtc_id;
    drmModeFreeEncoder(e);
    if (crtc == g_crtc_id) return;
    shim_log("panel stolen: bound to crtc %u, retaking %u", crtc, g_crtc_id);
retake:
    {
        int rc = drmModeSetCrtc(g_master_fd, g_crtc_id, g_fbids[g_front], 0, 0, &g_conn_id, 1, &g_mode);
        shim_log("retake setcrtc rc=%d errno=%d", rc, errno);
    }
}

static void setup_panel(int fd) {
    if (!g_conf.loaded) {
        kx_conf_load(&g_conf, getenv("KOXIDE_CONF"));
        shim_log("config: secondary=%s mode=%s osd=%dms fps=%d",
                 g_conf.secondary_panel[0] ? g_conf.secondary_panel : "auto",
                 g_conf.panel_mode, g_conf.osd_ms, g_conf.capture_fps);
    }
    drmSetClientCap(fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1);
    drmModeResPtr res = real_getresources(fd);
    if (!res) { shim_log("no res"); return; }
    uint32_t conn = 0;
    for (int i = 0; i < res->count_connectors; i++) {
        drmModeConnectorPtr c = real_getconnector(fd, res->connectors[i]);
        if (is_our_panel(fd, c)) conn = c->connector_id;
        if (c) real_freeconnector(c);
    }
    if (!conn) { shim_log("panel 不在"); return; }
    drmModeConnectorPtr c = real_getconnector(fd, conn);
    if (!c || c->count_modes == 0) { shim_log("无模式"); if (c) real_freeconnector(c); return; }
    /* 行为边界：只有一块可用显示时不提供租约服务 */
    {
        int displays = 0;
        drmModeResPtr r2 = real_getresources(fd);
        if (r2) {
            for (int i = 0; i < r2->count_connectors; i++) {
                drmModeConnectorPtr cc = real_getconnector(fd, r2->connectors[i]);
                if (cc && cc->connection == DRM_MODE_CONNECTED && cc->count_modes > 0) displays++;
                if (cc) real_freeconnector(cc);
            }
            drmModeFreeResources(r2);
        }
        if (displays < 2) {
            shim_log("single display (%d), not offering lease service", displays);
            g_conn_id = 0;
            return;
        }
        shim_log("connected displays: %d", displays);
    }
    drmModeModeInfo mode = c->modes[0];
    if (strcmp(g_conf.panel_mode, "auto") != 0) {
        int w = 0, h = 0;
        if (sscanf(g_conf.panel_mode, "%dx%d", &w, &h) == 2) {
            for (int i = 0; i < c->count_modes; i++)
                if (c->modes[i].hdisplay == (uint32_t)w && c->modes[i].vdisplay == (uint32_t)h) { mode = c->modes[i]; break; }
            shim_log("panel_mode=%s -> %ux%u", g_conf.panel_mode, mode.hdisplay, mode.vdisplay);
        }
    }
    real_freeconnector(c);
    drmModePlaneResPtr pres = drmModeGetPlaneResources(fd);
    if (!pres) { shim_log("无 plane 资源"); return; }
    /* 用 connector 的 encoder 的 possible_crtcs 决定用哪根 pipe */
    uint32_t crtc = 0, plane = 0;
    drmModeConnectorPtr cc2 = real_getconnector(fd, conn);
    uint32_t enc_id = cc2 ? cc2->encoder_id : 0;
    if (cc2) real_freeconnector(cc2);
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
            if (e2 && e2->crtc_id)
                for (int ci = 0; ci < res->count_crtcs && ci < 32; ci++)
                    if (res->crtcs[ci] == e2->crtc_id) used_crtc[ci] = 1;
            if (e2) drmModeFreeEncoder(e2);
        }
        if (c2) real_freeconnector(c2);
    }
    for (int ci = 0; ci < res->count_crtcs && ci < 32; ci++) {
        if (used_crtc[ci]) shim_log("crtc %u in use by other connector, skip", res->crtcs[ci]);
    }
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
    if (!plane) { shim_log("无 crtc/plane"); return; }
    g_master_fd = fd; g_crtc_id = crtc; g_conn_id = conn;
    uint32_t pitch = 0;
    for (int i = 0; i < 2; i++) {
        uint32_t handle = 0; uint64_t size = 0;
        if (drmModeCreateDumbBuffer(fd, mode.hdisplay, mode.vdisplay, 32, 0, &handle, &pitch, &size)) { shim_log("dumb %d fail", i); return; }
        uint32_t fbi = 0;
        if (drmModeAddFB(fd, mode.hdisplay, mode.vdisplay, 24, 32, pitch, handle, &fbi)) { shim_log("addfb %d fail", i); return; }
        uint64_t off = 0;
        void *map = NULL;
        if (drmModeMapDumbBuffer(fd, handle, &off) != 0 ||
            (map = mmap(NULL, (size_t)pitch * mode.vdisplay, PROT_READ|PROT_WRITE, MAP_SHARED, fd, (off_t)off)) == MAP_FAILED) {
            shim_log("map %d fail errno=%d", i, errno); return;
        }
        g_fbids[i] = fbi; g_maps[i] = (unsigned char *)map;
        shim_log("buffer %d: fb=%u pitch=%u", i, fbi, pitch);
    }
    g_mode = mode;
    g_w = mode.hdisplay; g_h = mode.vdisplay; g_pitch = pitch;
    g_fb = g_maps[0];
    int rc = drmModeSetCrtc(fd, crtc, g_fbids[0], 0, 0, &conn, 1, &mode);
    shim_log("master setcrtc rc=%d crtc=%u plane=%u fb=%u %dx%d", rc, crtc, plane, g_fbids[0], mode.hdisplay, mode.vdisplay);
    if (rc != 0) return;
    render_on = 1;
    pthread_t th;
    if (pthread_create(&th, NULL, render_thread, NULL) == 0) pthread_detach(th);
    g_plane = plane;
    shim_log("hide plane %u", plane);
    if (!g_server_started) { pthread_t lt; if (pthread_create(&lt, NULL, lease_server, NULL) == 0) pthread_detach(lt); g_server_started = 1; }
    /* lease fd 保持打开，Kodi 就看不到这些对象 */

}
drmModePlaneResPtr drmModeGetPlaneResources(int fd) {
    static drmModePlaneResPtr (*real_pr)(int);
    if (!real_pr) real_pr = dlsym(RTLD_NEXT, "drmModeGetPlaneResources");
    drmModePlaneResPtr r = real_pr(fd);
    if (!r || g_disabled || !g_plane) return r;
    for (uint32_t i = 0; i < r->count_planes; i++) {
        if (r->planes[i] == g_plane) {
            shim_log("hide plane %u from Kodi", g_plane);
            memmove(&r->planes[i], &r->planes[i+1], (size_t)(r->count_planes-i-1)*sizeof(uint32_t));
            r->count_planes--; i--;
        }
    }
    return r;
}

drmModeResPtr drmModeGetResources(int fd) {
    init_once();
    if (g_disabled) return real_getresources(fd);
    pthread_mutex_lock(&lock);
    if (!inited) { inited = 1; real_setmaster(fd); setup_panel(fd); }
    pthread_mutex_unlock(&lock);
    drmModeResPtr r = real_getresources(fd);
    if (!r) return r;
    for (int i = 0; i < r->count_connectors; i++) {
        drmModeConnectorPtr c = real_getconnector(fd, r->connectors[i]);
        if (is_our_panel(fd, c)) {
            memmove(&r->connectors[i], &r->connectors[i+1], (size_t)(r->count_connectors-i-1)*sizeof(uint32_t));
            r->count_connectors--; i--;
        }
        if (c) real_freeconnector(c);
    }
    return r;
}
