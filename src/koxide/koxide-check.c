/* koxide-check — Kodi 启动前检查主屏；缺失时在所有屏上提示 F1=setup / Esc=跳过 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <stdint.h>
#include <time.h>
#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/input.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include "koxide_conf.h"
#include "koxide_text.h"

#define DRM_CARD "/dev/dri/card1"
#define DISABLED_FLAG "/run/koxide/disabled"

static const char *type_name(uint32_t t) {
    switch (t) {
    case DRM_MODE_CONNECTOR_HDMIA: return "HDMI-A";
    case DRM_MODE_CONNECTOR_HDMIB: return "HDMI-B";
    case DRM_MODE_CONNECTOR_DisplayPort: return "DP";
    case DRM_MODE_CONNECTOR_eDP: return "eDP";
    default: return "?";
    }
}

static void conn_name_of(drmModeConnectorPtr c, char *out, size_t cap) {
    snprintf(out, cap, "%s-%u", type_name(c->connector_type), c->connector_type_id);
}

static int is_connected(drmModeConnectorPtr c) { return c && c->connection == DRM_MODE_CONNECTED && c->count_modes > 0; }

static int find_keyboard(void) {
    DIR *d = opendir("/dev/input");
    if (!d) return -1;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "event", 5)) continue;
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/%s", e->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        unsigned long keys[KEY_CNT / (8 * sizeof(unsigned long)) + 1];
        memset(keys, 0, sizeof(keys));
        if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) >= 0) {
            int has_f1 = (keys[KEY_F1 / (8 * sizeof(unsigned long))] >> (KEY_F1 % (8 * sizeof(unsigned long)))) & 1;
            if (has_f1) { closedir(d); return fd; }
        }
        close(fd);
    }
    closedir(d);
    return -1;
}

static void draw_prompt(unsigned char *fb, uint32_t w, uint32_t h, uint32_t pitch) {
    for (uint32_t y = 0; y < h; y++)
        memset(fb + (size_t)y * pitch, 0x10, (size_t)w * 4);
    int scale = (int)h / 24;
    if (scale < 2) scale = 2;
    const char *lines[] = { "MAIN SCREEN NOT FOUND", "F1  = RUN KOXIDE-SETUP", "ESC = SKIP (KODI PICKS)" };
    int n = 3;
    int th = 7 * scale;
    int gap = th * 2;
    int y0 = ((int)h - (n * th + (n - 1) * gap)) / 2;
    for (int i = 0; i < n; i++) {
        int tw = kx_text_width(lines[i], scale);
        int x0 = ((int)w - tw) / 2;
        for (const char *p = lines[i]; *p; p++) {
            int idx = kx_font_index(*p);
            for (int row = 0; row < 7; row++) {
                unsigned char bits = kx_font[idx][row];
                for (int col = 0; col < 5; col++) {
                    if (!(bits & (0x10 >> col))) continue;
                    for (int sy = 0; sy < scale; sy++)
                        for (int sx = 0; sx < scale; sx++) {
                            int x = x0 + col * scale + sx, y = y0 + row * scale + sy;
                            if (x < 0 || y < 0 || x >= (int)w || y >= (int)h) continue;
                            unsigned char *q = fb + (size_t)y * pitch + (size_t)x * 4;
                            q[0] = 0xff; q[1] = 0xff; q[2] = 0xff; q[3] = 0xff;
                        }
                }
            }
            x0 += 6 * scale;
        }
        y0 += th + gap;
    }
}

struct shown { uint32_t crtc, conn, fb, handle; void *map; uint32_t pitch, height; };

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    struct koxide_conf conf;
    kx_conf_load(&conf, getenv("KOXIDE_CONF"));

    int fd = open(DRM_CARD, O_RDWR);
    if (fd < 0) { fprintf(stderr, "koxide-check: %s: %s\n", DRM_CARD, strerror(errno)); return 1; }
    drmModeResPtr res = drmModeGetResources(fd);
    if (!res) { fprintf(stderr, "koxide-check: no drm resources\n"); return 1; }

    /* 主屏是否在位；未配置主屏时：只要配置的副屏在位就认为主屏 OK（避免误报） */
    int main_ok = 1;
    if (conf.main_panel[0]) {
        main_ok = 0;
        for (int i = 0; i < res->count_connectors; i++) {
            drmModeConnectorPtr c = drmModeGetConnector(fd, res->connectors[i]);
            if (!c) continue;
            char n[32]; conn_name_of(c, n, sizeof(n));
            if (is_connected(c) && !strcmp(n, conf.main_panel)) main_ok = 1;
            drmModeFreeConnector(c);
        }
    }

    if (main_ok) { drmModeFreeResources(res); close(fd); return 0; }
    printf("koxide-check: main panel %s missing, showing prompt\n", conf.main_panel);

    if (drmSetMaster(fd) != 0) { printf("koxide-check: drmSetMaster failed (%s), continuing\n", strerror(errno)); }

    struct shown sh[8];
    int nsh = 0;
    for (int i = 0; i < res->count_connectors && nsh < 8; i++) {
        drmModeConnectorPtr c = drmModeGetConnector(fd, res->connectors[i]);
        if (!c) continue;
        if (!is_connected(c)) { drmModeFreeConnector(c); continue; }
        drmModeModeInfo mode = c->modes[0];
        uint32_t enc_id = c->encoder_id;
        drmModeEncoderPtr enc = enc_id ? drmModeGetEncoder(fd, enc_id) : NULL;
        uint32_t crtc = 0;
        for (int k = 0; k < res->count_crtcs; k++) if (!enc || (enc->possible_crtcs & (1u << k))) { crtc = res->crtcs[k]; break; }
        if (enc) drmModeFreeEncoder(enc);
        if (!crtc) { drmModeFreeConnector(c); continue; }
        uint32_t handle = 0, pitch = 0, fb = 0; uint64_t size = 0;
        if (drmModeCreateDumbBuffer(fd, mode.hdisplay, mode.vdisplay, 32, 0, &handle, &pitch, &size) != 0) { drmModeFreeConnector(c); continue; }
        if (drmModeAddFB(fd, mode.hdisplay, mode.vdisplay, 24, 32, pitch, handle, &fb) != 0) { drmModeFreeConnector(c); continue; }
        uint64_t off = 0; void *map = NULL;
        if (drmModeMapDumbBuffer(fd, handle, &off) == 0)
            map = mmap(NULL, (size_t)pitch * mode.vdisplay, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)off);
        if (!map || map == MAP_FAILED) { drmModeFreeConnector(c); continue; }
        draw_prompt((unsigned char *)map, mode.hdisplay, mode.vdisplay, pitch);
        if (drmModeSetCrtc(fd, crtc, fb, 0, 0, &c->connector_id, 1, &mode) == 0) {
            sh[nsh].crtc = crtc; sh[nsh].conn = c->connector_id; sh[nsh].fb = fb;
            sh[nsh].handle = handle; sh[nsh].map = map; sh[nsh].pitch = pitch; sh[nsh].height = mode.vdisplay;
            nsh++;
        }
        drmModeFreeConnector(c);
    }

    int kbd = find_keyboard();
    int chosen = 0; /* 0=timeout, 1=F1, 2=Esc */
    time_t t0 = time(NULL);
    while (time(NULL) - t0 < 30) {
        if (kbd >= 0) {
            struct input_event ev;
            while (read(kbd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                if (ev.type == EV_KEY && ev.value == 1) {
                    if (ev.code == KEY_F1) { chosen = 1; break; }
                    if (ev.code == KEY_ESC) { chosen = 2; break; }
                }
            }
            if (chosen) break;
        }
        usleep(50000);
    }
    if (kbd >= 0) close(kbd);
    for (int i = 0; i < nsh; i++) { munmap(sh[i].map, (size_t)sh[i].pitch * sh[i].height); }
    drmDropMaster(fd);
    drmModeFreeResources(res);
    close(fd);

    if (chosen == 1) {
        printf("koxide-check: F1 -> running koxide-setup\n");
        return system("/usr/local/bin/koxide-setup --interactive") == 0 ? 0 : 1;
    }
    printf("koxide-check: %s -> disabling shim for this boot\n", chosen == 2 ? "Esc" : "timeout");
    system("mkdir -p /run/koxide && touch " DISABLED_FLAG);
    return 0;
}
