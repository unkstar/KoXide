/* koxide-setup — 副屏配置工具：枚举 / 点亮识别 / 写入 panel.conf */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <termios.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include "koxide_text.h"

#define CONF_PATH "/etc/koxide/panel.conf"

static const char *type_name(uint32_t t) {
    switch (t) {
    case DRM_MODE_CONNECTOR_HDMIA: return "HDMI-A";
    case DRM_MODE_CONNECTOR_HDMIB: return "HDMI-B";
    case DRM_MODE_CONNECTOR_DisplayPort: return "DP";
    case DRM_MODE_CONNECTOR_eDP: return "eDP";
    default: return "?";
    }
}

static void edid_name(int fd, drmModeConnectorPtr c, char *out, size_t cap) {
    out[0] = 0;
    drmModeObjectPropertiesPtr props = drmModeObjectGetProperties(fd, c->connector_id, DRM_MODE_OBJECT_CONNECTOR);
    if (!props) return;
    for (uint32_t i = 0; i < props->count_props; i++) {
        drmModePropertyPtr p = drmModeGetProperty(fd, props->props[i]);
        if (!p) continue;
        if (!strcmp(p->name, "EDID")) {
            drmModePropertyBlobPtr blob = drmModeGetPropertyBlob(fd, (uint32_t)props->prop_values[i]);
            if (blob && blob->length > 128) {
                const unsigned char *e = (const unsigned char *)blob->data;
                for (int d = 54; d + 18 <= 126 && d + 18 <= (int)blob->length; d += 18) {
                    if (e[d] == 0 && e[d + 1] == 0 && e[d + 3] == 0xFC) {
                        int n = 0;
                        for (int k = 5; k < 18 && n < (int)cap - 1; k++) {
                            if (e[d + k] == 0x0a || e[d + k] == 0) break;
                            out[n++] = (char)e[d + k];
                        }
                        while (n > 0 && out[n - 1] == ' ') n--;
                        out[n] = 0;
                        break;
                    }
                }
            }
            if (blob) drmModeFreePropertyBlob(blob);
        }
        drmModeFreeProperty(p);
    }
    drmModeFreeObjectProperties(props);
}

static int cmd_list(void) {
    int fd = open("/dev/dri/card1", O_RDWR);
    if (fd < 0) { perror("open /dev/dri/card1"); return 1; }
    drmModeResPtr res = drmModeGetResources(fd);
    if (!res) { fprintf(stderr, "no resources\n"); return 1; }
    printf("%-3s %-10s %-10s %-12s %s\n", "#", "connector", "status", "name", "preferred");
    int idx = 0;
    for (int i = 0; i < res->count_connectors; i++) {
        drmModeConnectorPtr c = drmModeGetConnector(fd, res->connectors[i]);
        if (!c) continue;
        char name[64];
        edid_name(fd, c, name, sizeof(name));
        char conn[32];
        snprintf(conn, sizeof(conn), "%s-%u", type_name(c->connector_type), c->connector_type_id);
        printf("%-3d %-10s %-10s %-12s ", idx,
               conn, c->connection == DRM_MODE_CONNECTED ? "connected" : "disconnected",
               name[0] ? name : "-");
        if (c->count_modes) printf("%ux%u@%u", c->modes[0].hdisplay, c->modes[0].vdisplay, c->modes[0].vrefresh);
        printf("\n");
        idx++;
        drmModeFreeConnector(c);
    }
    drmModeFreeResources(res);
    close(fd);
    return 0;
}

static void draw_number(unsigned char *fb, uint32_t w, uint32_t h, uint32_t pitch, int num, int scale) {
    for (uint32_t y = 0; y < h; y++)
        memset(fb + (size_t)y * pitch, 0x20, (size_t)w * 4);
    char s[8];
    snprintf(s, sizeof(s), "%d", num);
    int tw = kx_text_width(s, scale), th = 7 * scale;
    int x0 = ((int)w - tw) / 2, y0 = ((int)h - th) / 2;
    for (const char *p = s; *p; p++) {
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
}

static int cmd_ping(const char *conn_name, int num, int seconds) {
    int fd = open("/dev/dri/card1", O_RDWR);
    if (fd < 0) { perror("open"); return 1; }
    if (drmSetMaster(fd) != 0) { fprintf(stderr, "drmSetMaster failed (Kodi still running?)\n"); return 1; }
    drmModeResPtr res = drmModeGetResources(fd);
    if (!res) return 1;
    uint32_t conn_id = 0;
    drmModeConnectorPtr conn = NULL;
    for (int i = 0; i < res->count_connectors; i++) {
        drmModeConnectorPtr c = drmModeGetConnector(fd, res->connectors[i]);
        if (!c) continue;
        char cn[32];
        snprintf(cn, sizeof(cn), "%s-%u", type_name(c->connector_type), c->connector_type_id);
        if (!strcmp(cn, conn_name)) { conn = c; conn_id = c->connector_id; break; }
        drmModeFreeConnector(c);
    }
    if (!conn || !conn->count_modes) { fprintf(stderr, "connector %s not found or no modes\n", conn_name); return 1; }
    drmModeModeInfo mode = conn->modes[0];
    uint32_t crtc_id = res->crtcs[0];
    drmModeEncoderPtr enc = conn->encoder_id ? drmModeGetEncoder(fd, conn->encoder_id) : NULL;
    if (enc) { for (int i = 0; i < res->count_crtcs; i++) if (enc->possible_crtcs & (1u << i)) { crtc_id = res->crtcs[i]; break; } drmModeFreeEncoder(enc); }
    uint32_t handle = 0, pitch = 0, fb_id = 0; uint64_t size = 0;
    if (drmModeCreateDumbBuffer(fd, mode.hdisplay, mode.vdisplay, 32, 0, &handle, &pitch, &size) != 0) { perror("dumb"); return 1; }
    if (drmModeAddFB(fd, mode.hdisplay, mode.vdisplay, 24, 32, pitch, handle, &fb_id) != 0) { perror("addfb"); return 1; }
    uint64_t off = 0; void *map = NULL;
    if (drmModeMapDumbBuffer(fd, handle, &off) == 0)
        map = mmap(NULL, (size_t)pitch * mode.vdisplay, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)off);
    if (!map || map == MAP_FAILED) { perror("mmap"); return 1; }
    int scale = mode.vdisplay / 6;
    draw_number((unsigned char *)map, mode.hdisplay, mode.vdisplay, pitch, num, scale);
    drmModeSetCrtc(fd, crtc_id, fb_id, 0, 0, &conn_id, 1, &mode);
    printf("showing %d on %s (%ux%u) for %ds\n", num, conn_name, mode.hdisplay, mode.vdisplay, seconds);
    sleep((unsigned)seconds);
    drmDropMaster(fd);
    close(fd);
    return 0;
}

static int cmd_write(const char *conn, const char *mode, int osd_ms, int fps) {
    FILE *f = fopen(CONF_PATH, "w");
    if (!f) { perror(CONF_PATH); return 1; }
    fprintf(f, "# KoXide 副屏配置（koxide-setup 生成）\n");
    fprintf(f, "secondary_panel = %s\n", conn);
    fprintf(f, "main_panel =\n");
    fprintf(f, "panel_mode = %s\n", mode);
    fprintf(f, "osd_ms = %d\n", osd_ms);
    fprintf(f, "capture_fps = %d\n", fps);
    fclose(f);
    printf("written %s: secondary=%s mode=%s osd=%dms fps=%d\n", CONF_PATH, conn, mode, osd_ms, fps);
    return 0;
}


static int ask(const char *prompt) {
    printf("%s", prompt); fflush(stdout);
    char buf[64];
    if (!fgets(buf, sizeof(buf), stdin)) return -1;
    return atoi(buf);
}

static int cmd_interactive(void) {
    printf("KoXide 副屏配置\n");
    system("systemctl stop kodi >/dev/null 2>&1");
    cmd_list();
    int idx = ask("\n输入要作为副屏的编号（#）：");
    if (idx < 0) { system("systemctl start kodi >/dev/null 2>&1"); return 1; }

    /* 枚举出第 idx 个连接器名 */
    int fd = open("/dev/dri/card1", O_RDWR);
    if (fd < 0) return 1;
    drmModeResPtr res = drmModeGetResources(fd);
    char conn[32] = ""; char pref[32] = "auto";
    int n = 0;
    for (int i = 0; res && i < res->count_connectors; i++) {
        drmModeConnectorPtr c = drmModeGetConnector(fd, res->connectors[i]);
        if (!c) continue;
        if (n == idx) {
            snprintf(conn, sizeof(conn), "%s-%u", type_name(c->connector_type), c->connector_type_id);
            if (c->count_modes) snprintf(pref, sizeof(pref), "%ux%u", c->modes[0].hdisplay, c->modes[0].vdisplay);
            drmModeFreeConnector(c);
            break;
        }
        n++;
        drmModeFreeConnector(c);
    }
    if (res) drmModeFreeResources(res);
    close(fd);
    if (!conn[0]) { printf("无效编号\n"); system("systemctl start kodi >/dev/null 2>&1"); return 1; }

    for (int round = 0; round < 3; round++) {
        char cmd[128];
        snprintf(cmd, sizeof(cmd), "/usr/local/bin/koxide-setup --ping %s %d 4", conn, idx);
        system(cmd);
        int ok = ask("刚才闪出数字的是你要的副屏吗？[1=是 0=否]: ");
        if (ok == 1) break;
        if (ok == 0) { printf("请重新选择\n"); return cmd_interactive(); }
    }

    printf("\n分辨率：默认 %s（回车=自动，或输入 WxH）\n", pref);
    char buf[32];
    printf("> "); fflush(stdout);
    char mode[32];
    if (fgets(buf, sizeof(buf), stdin) && buf[0] != '\n' && buf[0]) {
        buf[strcspn(buf, "\n")] = 0;
        snprintf(mode, sizeof(mode), "%s", buf);
    } else snprintf(mode, sizeof(mode), "auto");

    cmd_write(conn, mode, 3000, 60);
    system("systemctl start kodi >/dev/null 2>&1");
    printf("已启动 Kodi\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) { if (isatty(0)) return cmd_interactive(); return cmd_list(); }
    if (!strcmp(argv[1], "--list")) return cmd_list();
    if (!strcmp(argv[1], "--interactive")) return cmd_interactive();
    if (!strcmp(argv[1], "--ping") && argc >= 3) {
        int num = argc >= 4 ? atoi(argv[3]) : 1;
        int secs = argc >= 5 ? atoi(argv[4]) : 5;
        return cmd_ping(argv[2], num, secs);
    }
    if (!strcmp(argv[1], "--write") && argc >= 3) {
        const char *mode = "auto"; int osd = 3000, fps = 60;
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "--mode") && i + 1 < argc) mode = argv[++i];
            else if (!strcmp(argv[i], "--osd-ms") && i + 1 < argc) osd = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--fps") && i + 1 < argc) fps = atoi(argv[++i]);
        }
        return cmd_write(argv[2], mode, osd, fps);
    }
    fprintf(stderr, "usage: koxide-setup [--list | --ping <conn> [num] [secs] | --write <conn> [--mode auto|WxH] [--osd-ms N] [--fps N]]\n");
    return 2;
}
