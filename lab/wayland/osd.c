/* osd.c — layer-shell 输入源角标 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <sys/mman.h>
#include <wayland-client.h>
#include "layer-shell-client.h"
#include "koxide_text.h"

static struct wl_shm *g_shm;
static struct zwlr_layer_shell_v1 *g_shell;
static struct wl_compositor *g_comp;
static struct wl_output *g_output;
static struct wl_surface *g_surface;
static struct zwlr_layer_surface_v1 *g_layer;
static struct wl_buffer *g_buffer;
static void *g_pixels;
static int g_w, g_h;
static int g_shown;
static unsigned long g_hide_at_ms;

static unsigned long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static int create_shm_buffer(void) {
    int stride = g_w * 4;
    int size = stride * g_h;
    int fd = memfd_create("koxide-osd", MFD_CLOEXEC);
    if (fd < 0) return -1;
    if (ftruncate(fd, size) < 0) { close(fd); return -1; }
    g_pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (g_pixels == MAP_FAILED) { close(fd); return -1; }
    struct wl_shm_pool *pool = wl_shm_create_pool(g_shm, fd, size);
    g_buffer = wl_shm_pool_create_buffer(pool, 0, g_w, g_h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return 0;
}

static void paint(const char *text) {
    unsigned int *px = (unsigned int *)g_pixels;
    for (int i = 0; i < g_w * g_h; i++) px[i] = 0xE6000000u;
    int scale = 3;
    int tw = kx_text_width(text, scale), th = 7 * scale;
    int x0 = (g_w - tw) / 2, y0 = (g_h - th) / 2;
    for (const char *p = text; *p; p++) {
        int idx = kx_font_index(*p);
        for (int row = 0; row < 7; row++) {
            unsigned char bits = kx_font[idx][row];
            for (int col = 0; col < 5; col++) {
                if (!(bits & (0x10 >> col))) continue;
                for (int sy = 0; sy < scale; sy++)
                    for (int sx = 0; sx < scale; sx++) {
                        int x = x0 + col * scale + sx, y = y0 + row * scale + sy;
                        if (x < 0 || y < 0 || x >= g_w || y >= g_h) continue;
                        px[y * g_w + x] = 0xFFFFFFFFu;
                    }
            }
        }
        x0 += 6 * scale;
    }
}

static void layer_configure(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h) {
    (void)d; (void)w; (void)h;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    if (!g_buffer && create_shm_buffer() == 0) {
        paint("INPUT: WAYLAND");
        wl_surface_attach(g_surface, g_buffer, 0, 0);
        wl_surface_commit(g_surface);
        g_shown = 1;
    }
}
static void layer_closed(void *d, struct zwlr_layer_surface_v1 *ls) { (void)d; (void)ls; }
static const struct zwlr_layer_surface_v1_listener layer_listener = { .configure = layer_configure, .closed = layer_closed };

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
    (void)d; (void)ver;
    if (!strcmp(iface, wl_shm_interface.name)) g_shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, wl_compositor_interface.name)) g_comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name)) g_shell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, 1);
}
static const struct wl_registry_listener reg_listener = { .global = reg_global };

void osd_init(struct wl_display *dpy, struct wl_output *out) {
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_listener, NULL);
    wl_display_roundtrip(dpy);
    if (!g_shm || !g_comp || !g_shell || !out) return;
    g_output = out;
    g_w = 420; g_h = 60;
}

void osd_show(int duration_ms) {
    if (!g_shm || !g_comp || !g_shell || !g_output) return;
    if (!g_surface) {
        g_surface = wl_compositor_create_surface(g_comp);
        g_layer = zwlr_layer_shell_v1_get_layer_surface(g_shell, g_surface, g_output,
                    ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "koxide-osd");
        zwlr_layer_surface_v1_add_listener(g_layer, &layer_listener, NULL);
        zwlr_layer_surface_v1_set_size(g_layer, g_w, g_h);
        zwlr_layer_surface_v1_set_anchor(g_layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_margin(g_layer, 32, 32, 0, 0);
        zwlr_layer_surface_v1_set_exclusive_zone(g_layer, 0);
        wl_surface_commit(g_surface);
    }
    g_hide_at_ms = now_ms() + (unsigned long)(duration_ms > 0 ? duration_ms : 1);
}

void osd_tick(void) {
    if (!g_shown) return;
    if (now_ms() < g_hide_at_ms) return;
    if (g_buffer) { wl_buffer_destroy(g_buffer); g_buffer = NULL; }
    if (g_pixels) { munmap(g_pixels, (size_t)g_w * g_h * 4); g_pixels = NULL; }
    g_shown = 0;
    if (g_layer) { zwlr_layer_surface_v1_destroy(g_layer); g_layer = NULL; }
    if (g_surface) { wl_surface_destroy(g_surface); g_surface = NULL; }
}
