/* kx-xinject — 接收 host 触摸桥的 "x y state" 流（tcp 9500），用 XTest 注入 X（xvfb/xorg 后端） */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>

#define RAW_W 16384
#define RAW_H 9600

static int kx_dbg = 0;

int main(int argc, char **argv) {
    const char *disp = argc > 1 ? argv[1] : ":99";
    kx_dbg = getenv("KX_DEBUG") != NULL;
    int port = argc > 2 ? atoi(argv[2]) : 9500;
    Display *dpy = XOpenDisplay(disp);
    if (!dpy) { fprintf(stderr, "kx-xinject: cannot open %s\n", disp); return 1; }
    int scr = DefaultScreen(dpy);
    int sw = DisplayWidth(dpy, scr), sh = DisplayHeight(dpy, scr);

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_addr.s_addr = htonl(INADDR_ANY); sa.sin_port = htons((uint16_t)port);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) { fprintf(stderr, "kx-xinject: bind %d: %s\n", port, strerror(errno)); return 1; }
    if (listen(srv, 2) < 0) { fprintf(stderr, "kx-xinject: listen: %s\n", strerror(errno)); return 1; }
    const char *allow = getenv("KX_TOUCH_ALLOW");
    if (!allow || !*allow) allow = "127.0.0.1,192.168.2.10";
    fprintf(stderr, "kx-xinject: %d -> %s %dx%d (raw %dx%d), allow=%s\n", port, disp, sw, sh, RAW_W, RAW_H, allow);

    for (;;) {
        struct sockaddr_in peer; socklen_t plen = sizeof(peer);
        int c = accept(srv, (struct sockaddr *)&peer, &plen);
        if (c < 0) { if (errno == EINTR) continue; break; }
        char ip[64]; inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
        if (!strstr(allow, ip)) {
            fprintf(stderr, "kx-xinject: rejected peer %s\n", ip);
            close(c);
            continue;
        }
        fprintf(stderr, "kx-xinject: touch client connected from %s\n", ip);
        char buf[512]; size_t len = 0; int down = 0;
        for (;;) {
            ssize_t n = recv(c, buf + len, sizeof(buf) - len - 1, 0);
            if (n <= 0) break;
            len += (size_t)n; buf[len] = 0;
            char *line;
            while ((line = strchr(buf, (int)10))) {
                *line = 0;
                int rx = 0, ry = 0, st = 0;
                if (sscanf(buf, "%d %d %d", &rx, &ry, &st) == 3) {
                    if (rx < 0) rx = 0; if (rx > RAW_W) rx = RAW_W;
                    if (ry < 0) ry = 0; if (ry > RAW_H) ry = RAW_H;
                    int x = rx * sw / RAW_W, y = ry * sh / RAW_H;
                    if (kx_dbg) fprintf(stderr, "touch raw=%d,%d st=%d -> %d,%d\n", rx, ry, st, x, y);
                    XTestFakeMotionEvent(dpy, scr, x, y, CurrentTime);
                    if (st && !down) { XTestFakeButtonEvent(dpy, 1, True, CurrentTime); down = 1; }
                    else if (!st && down) { XTestFakeButtonEvent(dpy, 1, False, CurrentTime); down = 0; }
                    XFlush(dpy);
                }
                memmove(buf, line + 1, len - (size_t)(line - buf));
                len -= (size_t)(line - buf) + 1;
                buf[len] = 0;
            }
        }
        close(c);
        fprintf(stderr, "kx-xinject: touch client gone\n");
    }
    return 0;
}
