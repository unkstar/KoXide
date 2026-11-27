/* wl-inject —— 把触摸坐标通过 zwlr_virtual_pointer 注入 sway（无需 session/libinput）
 * 支持共享 Unix socket（推荐，默认 /opt/panel/touch-wayland.sock，0660 root:koxide + SO_PEERCRED）
 * 以及可选兼容 TCP 端口（--port 9500 + KX_TOUCH_ALLOW 白名单）。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <ctype.h>
#include <signal.h>
#include <unistd.h>
#include <stdint.h>
#include <time.h>
#include <poll.h>
#include <grp.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <wayland-client.h>
#include "virtual-pointer-unstable-v1-client.h"

#define DEFAULT_RAW_W 16384
#define DEFAULT_RAW_H 9600
#define DEFAULT_SCREEN_W 2048
#define DEFAULT_SCREEN_H 1536
#define BTN_LEFT 0x110

static struct zwlr_virtual_pointer_manager_v1 *manager;
static struct wl_seat *seat;
static struct wl_output *output;
static struct zwlr_virtual_pointer_v1 *vp;
static struct wl_display *display;
static int g_screen_w = DEFAULT_SCREEN_W;
static int g_screen_h = DEFAULT_SCREEN_H;
static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig) { (void)sig; g_stop = 1; }

static int ip_allowed(const char *allow, const char *ip) {
    if (!allow || !*allow || !ip || !*ip) return 0;
    const char *p = allow;
    while (*p) {
        while (*p && (*p == ',' || isspace((unsigned char)*p))) p++;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != ',' && !isspace((unsigned char)*p)) p++;
        size_t len = (size_t)(p - start);
        if (len == strlen(ip) && memcmp(start, ip, len) == 0) return 1;
    }
    return 0;
}

static void out_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph,
                         int32_t sub, const char *make, const char *model, int32_t tr) {
    (void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph; (void)sub; (void)make; (void)model; (void)tr;
}
static void out_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {
    (void)d; (void)o; (void)refresh;
    if ((flags & WL_OUTPUT_MODE_CURRENT) && w > 0 && h > 0) {
        g_screen_w = w;
        g_screen_h = h;
    }
}
static void out_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void out_scale(void *d, struct wl_output *o, int32_t factor) { (void)d; (void)o; (void)factor; }
static const struct wl_output_listener out_listener = {
    .geometry = out_geometry, .mode = out_mode, .done = out_done, .scale = out_scale,
};

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
    (void)d;
    if (!strcmp(iface, zwlr_virtual_pointer_manager_v1_interface.name))
        manager = wl_registry_bind(r, name, &zwlr_virtual_pointer_manager_v1_interface, ver < 1 ? ver : 1);
    else if (!strcmp(iface, wl_seat_interface.name) && !seat)
        seat = wl_registry_bind(r, name, &wl_seat_interface, 1);
    else if (!strcmp(iface, wl_output_interface.name) && !output) {
        output = wl_registry_bind(r, name, &wl_output_interface, ver < 2 ? ver : 2);
        wl_output_add_listener(output, &out_listener, NULL);
    }
}
static const struct wl_registry_listener reg_listener = { .global = reg_global };

static uint32_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000UL + ts.tv_nsec / 1000000UL);
}

static int open_unix_listener(const char *path) {
    unlink(path);
    int srv = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (srv < 0) { perror("unix socket"); return -1; }
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof(sa.sun_path) - 1);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("unix bind"); close(srv); return -1; }
    chmod(path, 0660);
    struct group *gr = getgrnam("koxide");
    if (gr) { (void)chown(path, 0, gr->gr_gid); }
    if (listen(srv, 4) < 0) { perror("unix listen"); close(srv); return -1; }
    return srv;
}

static int open_tcp_listener(int port) {
    int srv = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (srv < 0) { perror("tcp socket"); return -1; }
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_addr.s_addr = htonl(INADDR_ANY); sa.sin_port = htons((uint16_t)port);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("tcp bind"); close(srv); return -1; }
    if (listen(srv, 4) < 0) { perror("tcp listen"); close(srv); return -1; }
    return srv;
}

static void serve_client(int c, int raw_w, int raw_h, int dbg) {
    char buf[512]; size_t len = 0; int down = 0;
    while (!g_stop) {
        if (len >= sizeof(buf) - 1) len = 0;
        struct pollfd pf = { c, POLLIN, 0 };
        int pr = poll(&pf, 1, 500);
        if (pr < 0) { if (errno == EINTR) continue; break; }
        if (pr == 0) { wl_display_dispatch_pending(display); continue; }
        ssize_t n = recv(c, buf + len, sizeof(buf) - len - 1, 0);
        if (n <= 0) break;
        len += (size_t)n; buf[len] = 0;
        char *line;
        while ((line = strchr(buf, '\n'))) {
            *line = 0;
            int rx = 0, ry = 0, st = 0;
            if (sscanf(buf, "%d %d %d", &rx, &ry, &st) == 3) {
                if (rx < 0) rx = 0;
                if (rx > raw_w) rx = raw_w;
                if (ry < 0) ry = 0;
                if (ry > raw_h) ry = raw_h;
                uint32_t x = (uint32_t)((long long)rx * g_screen_w / raw_w);
                uint32_t y = (uint32_t)((long long)ry * g_screen_h / raw_h);
                if (dbg) fprintf(stderr, "touch raw=%d,%d st=%d -> %u,%u\n", rx, ry, st, x, y);
                zwlr_virtual_pointer_v1_motion_absolute(vp, now_ms(), x, y, (uint32_t)g_screen_w, (uint32_t)g_screen_h);
                if (st && !down) {
                    zwlr_virtual_pointer_v1_button(vp, now_ms(), BTN_LEFT, 1);
                    down = 1;
                } else if (!st && down) {
                    zwlr_virtual_pointer_v1_button(vp, now_ms(), BTN_LEFT, 0);
                    down = 0;
                }
                wl_display_flush(display);
            }
            size_t consumed = (size_t)(line - buf) + 1;
            size_t remain = len - consumed;
            memmove(buf, line + 1, remain);
            len = remain;
            buf[len] = 0;
        }
    }
    if (down) {
        zwlr_virtual_pointer_v1_button(vp, now_ms(), BTN_LEFT, 0);
        wl_display_flush(display);
    }
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);

    const char *unix_path = NULL;
    int port = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--unix") && i + 1 < argc) unix_path = argv[++i];
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
    }
    if (!unix_path && port <= 0) unix_path = "/opt/panel/touch-wayland.sock";

    int raw_w = DEFAULT_RAW_W, raw_h = DEFAULT_RAW_H;
    const char *ew = getenv("KX_TOUCH_RAW_W"); if (ew && atoi(ew) > 0) raw_w = atoi(ew);
    const char *eh = getenv("KX_TOUCH_RAW_H"); if (eh && atoi(eh) > 0) raw_h = atoi(eh);
    int dbg = getenv("KX_DEBUG") != NULL;

    display = wl_display_connect(NULL);
    if (!display) { fprintf(stderr, "wl-inject: wayland connect failed\n"); return 1; }
    struct wl_registry *reg = wl_display_get_registry(display);
    wl_registry_add_listener(reg, &reg_listener, NULL);
    wl_display_roundtrip(display);
    wl_display_roundtrip(display);
    if (!manager) { fprintf(stderr, "wl-inject: no virtual pointer manager\n"); return 1; }

    const char *sw_env = getenv("KX_SCREEN_W"); if (sw_env && atoi(sw_env) > 0) g_screen_w = atoi(sw_env);
    const char *sh_env = getenv("KX_SCREEN_H"); if (sh_env && atoi(sh_env) > 0) g_screen_h = atoi(sh_env);

    vp = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(manager, seat);
    wl_display_roundtrip(display);

    int usrv = -1, tsrv = -1;
    if (unix_path) {
        usrv = open_unix_listener(unix_path);
        if (usrv < 0) return 1;
    }
    if (port > 0) {
        tsrv = open_tcp_listener(port);
        if (tsrv < 0) { if (usrv >= 0) close(usrv); return 1; }
    }

    const char *allow = getenv("KX_TOUCH_ALLOW");
    if (!allow || !*allow) allow = "127.0.0.1,192.168.2.10";
    fprintf(stderr, "wl-inject: %dx%d (raw %dx%d) seat=%s unix=%s tcp=%d allow=%s\n",
            g_screen_w, g_screen_h, raw_w, raw_h, seat ? "yes" : "null",
            unix_path ? unix_path : "-", port, allow);

    int one = 1;
    while (!g_stop) {
        wl_display_flush(display);
        struct pollfd pf[2];
        int np = 0;
        if (usrv >= 0) { pf[np].fd = usrv; pf[np].events = POLLIN; pf[np].revents = 0; np++; }
        if (tsrv >= 0) { pf[np].fd = tsrv; pf[np].events = POLLIN; pf[np].revents = 0; np++; }
        int pr = poll(pf, (nfds_t)np, 500);
        if (pr <= 0) continue;

        for (int k = 0; k < np && !g_stop; k++) {
            if (!(pf[k].revents & POLLIN)) continue;
            if (pf[k].fd == usrv) {
                int c = accept4(usrv, NULL, NULL, SOCK_CLOEXEC);
                if (c < 0) continue;
                struct ucred cr; socklen_t cl = sizeof(cr);
                if (getsockopt(c, SOL_SOCKET, SO_PEERCRED, &cr, &cl) == 0 && cr.uid != 0) {
                    fprintf(stderr, "wl-inject: rejected unix peer uid=%u\n", (unsigned)cr.uid);
                    close(c);
                    continue;
                }
                fprintf(stderr, "wl-inject: unix touch client connected\n");
                serve_client(c, raw_w, raw_h, dbg);
                close(c);
                fprintf(stderr, "wl-inject: unix touch client gone\n");
            } else if (pf[k].fd == tsrv) {
                struct sockaddr_in peer; socklen_t plen = sizeof(peer);
                int c = accept4(tsrv, (struct sockaddr *)&peer, &plen, SOCK_CLOEXEC);
                if (c < 0) continue;
                setsockopt(c, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
                char ip[64]; inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
                if (!ip_allowed(allow, ip)) {
                    fprintf(stderr, "wl-inject: rejected peer %s\n", ip);
                    close(c);
                    continue;
                }
                fprintf(stderr, "wl-inject: tcp touch client connected from %s\n", ip);
                serve_client(c, raw_w, raw_h, dbg);
                close(c);
                fprintf(stderr, "wl-inject: tcp touch client gone\n");
            }
        }
    }

    if (usrv >= 0) { close(usrv); unlink(unix_path); }
    if (tsrv >= 0) close(tsrv);
    wl_registry_destroy(reg);
    wl_display_disconnect(display);
    return 0;
}
