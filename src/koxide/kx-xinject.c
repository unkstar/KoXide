/* kx-xinject — 接收 host 触摸桥的 "x y state" 流（tcp 9500），用 XTest 注入 X（xvfb/xorg 后端） */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <ctype.h>
#include <signal.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>

#define DEFAULT_RAW_W 16384
#define DEFAULT_RAW_H 9600

static int kx_dbg = 0;

/* 精确匹配逗号分隔的 IP 白名单（防止 strstr 前缀/子串绕过） */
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

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);

    const char *disp = argc > 1 ? argv[1] : ":99";
    kx_dbg = getenv("KX_DEBUG") != NULL;
    int port = argc > 2 ? atoi(argv[2]) : 9500;
    int raw_w = DEFAULT_RAW_W, raw_h = DEFAULT_RAW_H;
    const char *ew = getenv("KX_TOUCH_RAW_W"); if (ew && atoi(ew) > 0) raw_w = atoi(ew);
    const char *eh = getenv("KX_TOUCH_RAW_H"); if (eh && atoi(eh) > 0) raw_h = atoi(eh);

    Display *dpy = XOpenDisplay(disp);
    if (!dpy) { fprintf(stderr, "kx-xinject: cannot open %s\n", disp); return 1; }
    int scr = DefaultScreen(dpy);
    int sw = DisplayWidth(dpy, scr), sh = DisplayHeight(dpy, scr);

    int srv = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (srv < 0) { fprintf(stderr, "kx-xinject: socket: %s\n", strerror(errno)); return 1; }
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_addr.s_addr = htonl(INADDR_ANY); sa.sin_port = htons((uint16_t)port);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        fprintf(stderr, "kx-xinject: bind %d: %s\n", port, strerror(errno));
        close(srv);
        return 1;
    }
    if (listen(srv, 4) < 0) {
        fprintf(stderr, "kx-xinject: listen: %s\n", strerror(errno));
        close(srv);
        return 1;
    }
    const char *allow = getenv("KX_TOUCH_ALLOW");
    if (!allow || !*allow) allow = "127.0.0.1,192.168.2.10";
    fprintf(stderr, "kx-xinject: %d -> %s %dx%d (raw %dx%d), allow=%s\n", port, disp, sw, sh, raw_w, raw_h, allow);

    for (;;) {
        struct sockaddr_in peer; socklen_t plen = sizeof(peer);
        int c = accept(srv, (struct sockaddr *)&peer, &plen);
        if (c < 0) { if (errno == EINTR) continue; break; }
        setsockopt(c, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
        char ip[64]; inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
        if (!ip_allowed(allow, ip)) {
            fprintf(stderr, "kx-xinject: rejected peer %s\n", ip);
            close(c);
            continue;
        }
        fprintf(stderr, "kx-xinject: touch client connected from %s\n", ip);
        char buf[512]; size_t len = 0; int down = 0;
        for (;;) {
            if (len >= sizeof(buf) - 1) {
                /* 丢弃超长畸形行，防止死循环 */
                len = 0;
            }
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
        close(c);
        fprintf(stderr, "kx-xinject: touch client gone\n");
    }
    close(srv);
    XCloseDisplay(dpy);
    return 0;
}
