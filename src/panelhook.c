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
#include <ctype.h>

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

static void check_panel_owner(void);
static void shim_log(const char *fmt, ...) {
    FILE *f = fopen("/var/log/kodi-panel-shim.log", "a"); if (!f) return;
    va_list ap; va_start(ap, fmt);
    fprintf(f, "[%ld] ", (long)time(NULL)); vfprintf(f, fmt, ap); fprintf(f, "\n");
    va_end(ap); fclose(f);
}
static void init_once(void) {
    if (real_getresources) return;
    real_getresources  = dlsym(RTLD_NEXT, "drmModeGetResources");
    real_getconnector  = dlsym(RTLD_NEXT, "drmModeGetConnector");
    real_freeconnector = dlsym(RTLD_NEXT, "drmModeFreeConnector");
    real_getcrtc       = dlsym(RTLD_NEXT, "drmModeGetCrtc");
    real_freecrtc      = dlsym(RTLD_NEXT, "drmModeFreeCrtc");
    real_setmaster     = dlsym(RTLD_NEXT, "drmSetMaster");
    shim_log("init");
}
static int is_our_panel(int fd, drmModeConnectorPtr c) {
    (void)fd;
    if (!c || c->connection != DRM_MODE_CONNECTED || c->count_modes == 0) return 0;
    if (c->connector_type != DRM_MODE_CONNECTOR_HDMIA) return 0;  /* 小屏在 HDMI，电视在 DP */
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

static void *render_thread(void *arg) {
    (void)arg;
    size_t fsz = (size_t)g_w * g_h * 4;
    const char *pipe_path = "/opt/panel/frame.pipe";
    for (;;) {
        if (!render_on) break;
        int fd = open(pipe_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) { draw_bars(); usleep(300000); continue; }
        int fl = fcntl(fd, F_GETFL, 0);
        if (fl >= 0) fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
        int eof = 0;
        while (render_on) {
            if (g_lease_active) { usleep(20000); continue; }
            { static time_t last_chk; time_t now = time(NULL);
              if (now - last_chk >= 2) { last_chk = now; check_panel_owner(); } }
            int back = 1 - g_front;
            unsigned char *dst = g_maps[back];
            if (!dst) { eof = 1; break; }
            size_t off = 0;
            while (off < fsz) {
                ssize_t n = read(fd, dst + off, fsz - off);
                if (n == 0) { eof = 1; break; }
                if (n < 0) { if (errno == EINTR) continue; eof = 1; break; }
                off += (size_t)n;
            }
            if (eof) break;
            if (drmModePageFlip(g_master_fd, g_crtc_id, g_fbids[back], 0, NULL) == 0)
                g_front = back;
            else
                usleep(2000);
        }
        close(fd);
        if (!render_on) break;
        draw_bars();
        usleep(300000);
    }
    return NULL;
}


/* ---- DRM lease：出租副屏 + 强制收回 ---- */
static void *lease_server(void *arg) {
    (void)arg;
    const char *path = "/opt/panel/lease.sock";
    unlink(path);
    int srv = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (srv < 0) { shim_log("lease socket fail errno=%d", errno); return NULL; }
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof(sa.sun_path) - 1);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        shim_log("lease bind fail errno=%d", errno); close(srv); return NULL;
    }
    chmod(path, 0666);
    if (listen(srv, 4) < 0) { shim_log("lease listen fail errno=%d", errno); close(srv); return NULL; }
    shim_log("lease server on %s", path);
    int conn = -1;
    for (;;) {
        struct pollfd pf[2];
        pf[0].fd = srv; pf[0].events = POLLIN; pf[0].revents = 0;
        pf[1].fd = conn; pf[1].events = POLLIN; pf[1].revents = 0;
        int pr = poll(pf, conn >= 0 ? 2 : 1, 200);
        if (pr < 0) { if (errno == EINTR) continue; usleep(100000); continue; }
        if (conn >= 0 && pf[1].revents) {
            char buf[64];
            ssize_t n = recv(conn, buf, sizeof(buf) - 1, MSG_DONTWAIT);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) n = 1;
            if (n == 0) {
                int rrc = drmModeSetCrtc(g_master_fd, g_crtc_id, g_fbids[0], 0, 0, &g_conn_id, 1, &g_mode);
                shim_log("lease client gone, reclaim setcrtc rc=%d errno=%d", rrc, errno);
                g_lease_active = 0;
                close(conn); conn = -1;
            }
        }
        if (pf[0].revents & POLLIN) {
            int c = accept(srv, NULL, NULL);
            if (c < 0) continue;
            struct timeval tv; tv.tv_sec = 1; tv.tv_usec = 0;
            setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            char cmd[32]; memset(cmd, 0, sizeof(cmd));
            ssize_t cn = recv(c, cmd, sizeof(cmd) - 1, 0);
            if (cn > 0 && strncmp(cmd, "REVOKE", 6) == 0) {
                int rrc = drmModeRevokeLease(g_master_fd, g_lessee_id);
                shim_log("revoke lease id=%u rc=%d errno=%d", g_lessee_id, rrc, errno);
                int src = drmModeSetCrtc(g_master_fd, g_crtc_id, g_fbids[0], 0, 0, &g_conn_id, 1, &g_mode);
                shim_log("revoked, reclaim setcrtc rc=%d", src);
                if (conn >= 0) { close(conn); conn = -1; }
                g_lease_active = 0;
                ssize_t w = write(c, "OK\n", 3); (void)w;
                close(c);
                continue;
            }
            if (conn >= 0) {
                struct ucred cred; socklen_t cl = sizeof(cred);
                int alive = 0;
                if (getsockopt(c, SOL_SOCKET, SO_PEERCRED, &cred, &cl) == 0 && cred.pid > 0)
                    alive = (kill(cred.pid, 0) == 0 || errno == EPERM);
                if (alive) {
                    shim_log("lease busy: pid %d still holds it", (int)cred.pid);
                    ssize_t w = write(c, "BUSY\n", 5); (void)w;
                    close(c);
                    continue;
                }
                shim_log("stale lease client (pid gone), taking over");
                drmModeRevokeLease(g_master_fd, g_lessee_id);
                close(conn); conn = -1;
                g_lease_active = 0;
            }
            g_lessee_id = 0;
            g_lease_active = 1;
            usleep(200000);
            uint32_t objs[3];
            objs[0] = g_crtc_id; objs[1] = g_conn_id; objs[2] = g_plane;
            struct drm_mode_create_lease cl;
            memset(&cl, 0, sizeof(cl));
            cl.object_ids = (uint64_t)(uintptr_t)objs;
            cl.object_count = 3;
            cl.flags = 0;
            int rc = ioctl(g_master_fd, DRM_IOCTL_MODE_CREATE_LEASE, &cl);
            shim_log("create_lease rc=%d errno=%d lessee=%u fd=%u", rc, errno, cl.lessee_id, cl.fd);
            if (rc < 0) { close(c); g_lease_active = 0; continue; }
            uint32_t hdr[4];
            hdr[0] = g_conn_id; hdr[1] = g_crtc_id; hdr[2] = g_plane; hdr[3] = cl.lessee_id;
            int lease_fd = (int)cl.fd;
            struct msghdr msg; memset(&msg, 0, sizeof(msg));
            char cbuf[CMSG_SPACE(sizeof(int))]; memset(cbuf, 0, sizeof(cbuf));
            struct iovec io = { .iov_base = hdr, .iov_len = sizeof(hdr) };
            msg.msg_iov = &io; msg.msg_iovlen = 1;
            msg.msg_control = cbuf; msg.msg_controllen = sizeof(cbuf);
            struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
            cm->cmsg_level = SOL_SOCKET; cm->cmsg_type = SCM_RIGHTS;
            cm->cmsg_len = CMSG_LEN(sizeof(int));
            memcpy(CMSG_DATA(cm), &lease_fd, sizeof(int));
            ssize_t n = sendmsg(c, &msg, 0);
            g_lessee_id = cl.lessee_id;
            shim_log("lease sent n=%zd lease_fd=%d", n, lease_fd);
            close(lease_fd);
            conn = c;
        }
    }
    return NULL;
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
    drmModeModeInfo mode = c->modes[0];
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
    for (int ci = 0; ci < res->count_crtcs && !plane; ci++) {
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
    pthread_t lt;
    if (pthread_create(&lt, NULL, lease_server, NULL) == 0) pthread_detach(lt);
    /* lease fd 保持打开，Kodi 就看不到这些对象 */

}
drmModePlaneResPtr drmModeGetPlaneResources(int fd) {
    static drmModePlaneResPtr (*real_pr)(int);
    if (!real_pr) real_pr = dlsym(RTLD_NEXT, "drmModeGetPlaneResources");
    drmModePlaneResPtr r = real_pr(fd);
    if (!r || !g_plane) return r;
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
