/* wl-inject —— 把触摸坐标通过 zwlr_virtual_pointer 注入 sway（无需 session/libinput）
 * 协议：TCP 9500，行格式 "x y down"，raw 坐标默认 16384x9600（与 kx-xinject 及 wch.cn TouchScreen 一致）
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
#include <sys/socket.h>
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

int main(void) {
    signal(SIGPIPE, SIG_IGN);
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

    int srv = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (srv < 0) { perror("socket"); return 1; }
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_addr.s_addr = htonl(INADDR_ANY); sa.sin_port = htons(9500);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("bind"); close(srv); return 1; }
    if (listen(srv, 4) < 0) { perror("listen"); close(srv); return 1; }

    const char *allow = getenv("KX_TOUCH_ALLOW");
    if (!allow || !*allow) allow = "127.0.0.1,192.168.2.10";
    fprintf(stderr, "wl-inject: 9500 -> %dx%d (raw %dx%d), seat=%s, allow=%s\n",
            g_screen_w, g_screen_h, raw_w, raw_h, seat ? "yes" : "null", allow);

    for (;;) {
        wl_display_flush(display);
        struct sockaddr_in peer; socklen_t plen = sizeof(peer);
        int c = accept(srv, (struct sockaddr *)&peer, &plen);
        if (c < 0) { if (errno == EINTR) continue; break; }
        setsockopt(c, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
        char ip[64]; inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
        if (!ip_allowed(allow, ip)) {
            fprintf(stderr, "wl-inject: rejected peer %s\n", ip);
            close(c);
            continue;
        }
        fprintf(stderr, "wl-inject: touch client connected from %s\n", ip);
        char buf[512]; size_t len = 0; int down = 0;
        for (;;) {
            if (len >= sizeof(buf) - 1) len = 0;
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
        close(c);
        fprintf(stderr, "wl-inject: touch client gone\n");
    }
    close(srv);
    wl_registry_destroy(reg);
    wl_display_disconnect(display);
    return 0;
}
