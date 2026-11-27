/* kx-xinject — 接收宿主触摸桥的 "x y state" 流，用 XTest 注入 X（xvfb/xorg 后端）
 * 支持共享 Unix socket（推荐，免 IP/端口配置，0660 root:koxide + SO_PEERCRED）与兼容 TCP 监听。
 * 用法：
 *   kx-xinject [:99] [--unix /opt/panel/touch-x.sock] [--port 9500]
 *   kx-xinject :99 9500     # 兼容旧位置参数
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <ctype.h>
#include <signal.h>
#include <poll.h>
#include <grp.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>

#define DEFAULT_RAW_W 16384
#define DEFAULT_RAW_H 9600

static int kx_dbg = 0;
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

static int open_unix_listener(const char *path) {
    unlink(path);
    int srv = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (srv < 0) { fprintf(stderr, "kx-xinject: unix socket: %s\n", strerror(errno)); return -1; }
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof(sa.sun_path) - 1);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        fprintf(stderr, "kx-xinject: bind %s: %s\n", path, strerror(errno));
        close(srv);
        return -1;
    }
    chmod(path, 0660);
    struct group *gr = getgrnam("koxide");
    if (gr) { (void)chown(path, 0, gr->gr_gid); }
    if (listen(srv, 4) < 0) {
        fprintf(stderr, "kx-xinject: listen %s: %s\n", path, strerror(errno));
        close(srv);
        return -1;
    }
    return srv;
}

static int open_tcp_listener(int port) {
    int srv = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (srv < 0) { fprintf(stderr, "kx-xinject: tcp socket: %s\n", strerror(errno)); return -1; }
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_addr.s_addr = htonl(INADDR_ANY); sa.sin_port = htons((uint16_t)port);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        fprintf(stderr, "kx-xinject: bind %d: %s\n", port, strerror(errno));
        close(srv);
        return -1;
    }
    if (listen(srv, 4) < 0) {
        fprintf(stderr, "kx-xinject: listen %d: %s\n", port, strerror(errno));
        close(srv);
        return -1;
    }
    return srv;
}

static void serve_client(int c, Display *dpy, int scr, int sw, int sh, int raw_w, int raw_h) {
    char buf[512]; size_t len = 0; int down = 0;
    while (!g_stop) {
        if (len >= sizeof(buf) - 1) len = 0;
        struct pollfd pf = { c, POLLIN, 0 };
        int pr = poll(&pf, 1, 500);
        if (pr < 0) { if (errno == EINTR) continue; break; }
        if (pr == 0) continue;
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
                int x = (int)((long long)rx * sw / raw_w);
                int y = (int)((long long)ry * sh / raw_h);
                if (kx_dbg) fprintf(stderr, "touch raw=%d,%d st=%d -> %d,%d\n", rx, ry, st, x, y);
                XTestFakeMotionEvent(dpy, scr, x, y, CurrentTime);
                if (st && !down) { XTestFakeButtonEvent(dpy, 1, True, CurrentTime); down = 1; }
                else if (!st && down) { XTestFakeButtonEvent(dpy, 1, False, CurrentTime); down = 0; }
                XFlush(dpy);
            }
            size_t consumed = (size_t)(line - buf) + 1;
            size_t remain = len - consumed;
            memmove(buf, line + 1, remain);
            len = remain;
            buf[len] = 0;
        }
    }
    if (down) {
        XTestFakeButtonEvent(dpy, 1, False, CurrentTime);
        XFlush(dpy);
    }
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);

    const char *disp = ":99";
    const char *unix_path = NULL;
    int port = 0;
    int saw_pos = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--unix") && i + 1 < argc) unix_path = argv[++i];
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--display") && i + 1 < argc) disp = argv[++i];
        else if (argv[i][0] != '-') {
            if (saw_pos == 0) disp = argv[i];
            else if (saw_pos == 1) port = atoi(argv[i]);
            saw_pos++;
        }
    }
    if (!unix_path && port <= 0) unix_path = "/opt/panel/touch-x.sock";

    kx_dbg = getenv("KX_DEBUG") != NULL;
    int raw_w = DEFAULT_RAW_W, raw_h = DEFAULT_RAW_H;
    const char *ew = getenv("KX_TOUCH_RAW_W"); if (ew && atoi(ew) > 0) raw_w = atoi(ew);
    const char *eh = getenv("KX_TOUCH_RAW_H"); if (eh && atoi(eh) > 0) raw_h = atoi(eh);

    Display *dpy = XOpenDisplay(disp);
    if (!dpy) { fprintf(stderr, "kx-xinject: cannot open %s\n", disp); return 1; }
    int scr = DefaultScreen(dpy);
    int sw = DisplayWidth(dpy, scr), sh = DisplayHeight(dpy, scr);

    int usrv = -1, tsrv = -1;
    if (unix_path) {
        usrv = open_unix_listener(unix_path);
        if (usrv < 0) { XCloseDisplay(dpy); return 1; }
    }
    if (port > 0) {
        tsrv = open_tcp_listener(port);
        if (tsrv < 0) { if (usrv >= 0) close(usrv); XCloseDisplay(dpy); return 1; }
    }

    const char *allow = getenv("KX_TOUCH_ALLOW");
    if (!allow || !*allow) allow = "127.0.0.1,192.168.2.10";
    fprintf(stderr, "kx-xinject: %s %dx%d (raw %dx%d) unix=%s tcp=%d allow=%s\n",
            disp, sw, sh, raw_w, raw_h, unix_path ? unix_path : "-", port, allow);

    int one = 1;
    while (!g_stop) {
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
                    fprintf(stderr, "kx-xinject: rejected unix peer uid=%u\n", (unsigned)cr.uid);
                    close(c);
                    continue;
                }
                fprintf(stderr, "kx-xinject: unix touch client connected\n");
                serve_client(c, dpy, scr, sw, sh, raw_w, raw_h);
                close(c);
                fprintf(stderr, "kx-xinject: unix touch client gone\n");
            } else if (pf[k].fd == tsrv) {
                struct sockaddr_in peer; socklen_t plen = sizeof(peer);
                int c = accept4(tsrv, (struct sockaddr *)&peer, &plen, SOCK_CLOEXEC);
                if (c < 0) continue;
                setsockopt(c, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
                char ip[64]; inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
                if (!ip_allowed(allow, ip)) {
                    fprintf(stderr, "kx-xinject: rejected peer %s\n", ip);
                    close(c);
                    continue;
                }
                fprintf(stderr, "kx-xinject: tcp touch client connected from %s\n", ip);
                serve_client(c, dpy, scr, sw, sh, raw_w, raw_h);
                close(c);
                fprintf(stderr, "kx-xinject: tcp touch client gone\n");
            }
        }
    }

    if (usrv >= 0) { close(usrv); unlink(unix_path); }
    if (tsrv >= 0) close(tsrv);
    XCloseDisplay(dpy);
    return 0;
}
