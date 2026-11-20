/* wl-inject —— 把触摸坐标通过 zwlr_virtual_pointer 注入 sway（无需 session/libinput）
 * 协议：TCP 9500，行格式 "x y down"（与旧 touch-inject 相同，坐标按 1024x768 换算）
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <stdint.h>
#include <time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <wayland-client.h>
#include "virtual-pointer-unstable-v1-client.h"

#define RAW_W 1024
#define RAW_H 768
#define SCREEN_W 2048
#define SCREEN_H 1536
#define BTN_LEFT 0x110

static struct zwlr_virtual_pointer_manager_v1 *manager;
static struct wl_seat *seat;
static struct zwlr_virtual_pointer_v1 *vp;
static struct wl_display *display;

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
    (void)d;
    if (!strcmp(iface, zwlr_virtual_pointer_manager_v1_interface.name))
        manager = wl_registry_bind(r, name, &zwlr_virtual_pointer_manager_v1_interface, ver < 1 ? ver : 1);
    else if (!strcmp(iface, wl_seat_interface.name) && !seat)
        seat = wl_registry_bind(r, name, &wl_seat_interface, 1);
}
static const struct wl_registry_listener reg_listener = { .global = reg_global };

static uint32_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

int main(void) {
    display = wl_display_connect(NULL);
    if (!display) { fprintf(stderr, "wayland connect failed\n"); return 1; }
    struct wl_registry *reg = wl_display_get_registry(display);
    wl_registry_add_listener(reg, &reg_listener, NULL);
    wl_display_roundtrip(display);
    wl_display_roundtrip(display);
    if (!manager) { fprintf(stderr, "no virtual pointer manager\n"); return 1; }

    vp = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(manager, seat);
    wl_display_roundtrip(display);
    printf("virtual pointer ready (seat=%s)\n", seat ? "yes" : "null");

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port = htons(9500);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("bind"); return 1; }
    if (listen(srv, 2) < 0) { perror("listen"); return 1; }
    printf("wl-inject listening on 9500\n");

    for (;;) {
        wl_display_flush(display);
        int c = accept(srv, NULL, NULL);
        if (c < 0) { if (errno == EINTR) continue; break; }
        printf("client connected\n");
        char buf[512];
        size_t len = 0;
        int down = 0;
        for (;;) {
            ssize_t n = recv(c, buf + len, sizeof(buf) - len - 1, 0);
            if (n <= 0) break;
            len += (size_t)n;
            buf[len] = 0;
            char *line;
            while ((line = strchr(buf, '\n'))) {
                *line = 0;
                int rx = 0, ry = 0, st = 0;
                if (sscanf(buf, "%d %d %d", &rx, &ry, &st) == 3) {
                    if (rx < 0) rx = 0;
                    if (rx > RAW_W) rx = RAW_W;
                    if (ry < 0) ry = 0;
                    if (ry > RAW_H) ry = RAW_H;
                    int x = rx * SCREEN_W / RAW_W;
                    int y = ry * SCREEN_H / RAW_H;
                    zwlr_virtual_pointer_v1_motion_absolute(vp, now_ms(), (uint32_t)x, (uint32_t)y, SCREEN_W, SCREEN_H);
                    if (st && !down) {
                        zwlr_virtual_pointer_v1_button(vp, now_ms(), BTN_LEFT, 1);
                        down = 1;
                    } else if (!st && down) {
                        zwlr_virtual_pointer_v1_button(vp, now_ms(), BTN_LEFT, 0);
                        down = 0;
                    }
                    wl_display_flush(display);
                }
                size_t rest = strlen(line + 1) + 1;
                memmove(buf, line + 1, rest);
                len = rest - 1;
            }
        }
        close(c);
        printf("client disconnected\n");
    }
    return 0;
}
