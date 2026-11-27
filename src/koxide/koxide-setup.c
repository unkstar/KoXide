/* koxide-setup — 副屏配置工具：自动发现 DRM 卡 / 枚举 / 点亮识别 / 原子写入 panel.conf */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm/drm_mode.h>
#include "koxide_text.h"

#define CONF_PATH "/etc/koxide/panel.conf"

static int open_drm_card(char *out_path, size_t cap) {
    const char *env_card = getenv("KOXIDE_DRM_CARD");
    if (env_card && *env_card) {
        int fd = open(env_card, O_RDWR | O_CLOEXEC);
        if (fd >= 0) {
            if (out_path) snprintf(out_path, cap, "%s", env_card);
            return fd;
        }
    }
    for (int i = 0; i < 8; i++) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/dri/card%d", i);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        drmModeResPtr res = drmModeGetResources(fd);
        if (res && res->count_connectors > 0) {
            drmModeFreeResources(res);
            if (out_path) snprintf(out_path, cap, "%s", path);
            return fd;
        }
        if (res) drmModeFreeResources(res);
        close(fd);
    }
    return -1;
}

static const char *type_name(uint32_t t) {
    switch (t) {
    case DRM_MODE_CONNECTOR_HDMIA: return "HDMI-A";
    case DRM_MODE_CONNECTOR_HDMIB: return "HDMI-B";
    case DRM_MODE_CONNECTOR_DisplayPort: return "DP";
    case DRM_MODE_CONNECTOR_eDP: return "eDP";
    case DRM_MODE_CONNECTOR_DVID: return "DVI-D";
    case DRM_MODE_CONNECTOR_VGA: return "VGA";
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
            if (blob && blob->length >= 128) {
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
    char card[32];
    int fd = open_drm_card(card, sizeof(card));
    if (fd < 0) { perror("open /dev/dri/card*"); return 1; }
    drmModeResPtr res = drmModeGetResources(fd);
    if (!res) { fprintf(stderr, "no resources on %s\n", card); close(fd); return 1; }
    printf("DRM device: %s\n", card);
    printf("%-3s %-10s %-12s %-16s %s\n", "#", "connector", "status", "name", "preferred");
    int idx = 0;
    for (int i = 0; i < res->count_connectors; i++) {
        drmModeConnectorPtr c = drmModeGetConnector(fd, res->connectors[i]);
        if (!c) continue;
        char name[64];
        edid_name(fd, c, name, sizeof(name));
        char conn[32];
        snprintf(conn, sizeof(conn), "%s-%u", type_name(c->connector_type), c->connector_type_id);
        printf("%-3d %-10s %-12s %-16s ", idx,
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
    if (scale < 2) scale = 2;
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
    int fd = open_drm_card(NULL, 0);
    if (fd < 0) { perror("open /dev/dri/card*"); return 1; }
    if (drmSetMaster(fd) != 0) {
        fprintf(stderr, "drmSetMaster failed (Kodi still running?)\n");
        close(fd);
        return 1;
    }
    drmModeResPtr res = drmModeGetResources(fd);
    if (!res) { drmDropMaster(fd); close(fd); return 1; }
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
    if (!conn || !conn->count_modes) {
        fprintf(stderr, "connector %s not found or no modes\n", conn_name);
        if (conn) drmModeFreeConnector(conn);
        drmModeFreeResources(res);
        drmDropMaster(fd);
        close(fd);
        return 1;
    }
    drmModeModeInfo mode = conn->modes[0];
    uint32_t crtc_id = res->crtcs[0];
    drmModeEncoderPtr enc = conn->encoder_id ? drmModeGetEncoder(fd, conn->encoder_id) : NULL;
    if (enc) {
        for (int i = 0; i < res->count_crtcs; i++)
            if (enc->possible_crtcs & (1u << i)) { crtc_id = res->crtcs[i]; break; }
        drmModeFreeEncoder(enc);
    }
    uint32_t handle = 0, pitch = 0, fb_id = 0; uint64_t size = 0;
    int rc = 1;
    if (drmModeCreateDumbBuffer(fd, mode.hdisplay, mode.vdisplay, 32, 0, &handle, &pitch, &size) == 0 &&
        drmModeAddFB(fd, mode.hdisplay, mode.vdisplay, 24, 32, pitch, handle, &fb_id) == 0) {
        uint64_t off = 0; void *map = NULL;
        if (drmModeMapDumbBuffer(fd, handle, &off) == 0)
            map = mmap(NULL, (size_t)pitch * mode.vdisplay, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)off);
        if (map && map != MAP_FAILED) {
            /* 7 行字高不超过屏幕高度的 60% */
            int scale = (int)mode.vdisplay / 12;
            draw_number((unsigned char *)map, mode.hdisplay, mode.vdisplay, pitch, num, scale);
            drmModeSetCrtc(fd, crtc_id, fb_id, 0, 0, &conn_id, 1, &mode);
            printf("showing %d on %s (%ux%u) for %ds\n", num, conn_name, mode.hdisplay, mode.vdisplay, seconds);
            sleep((unsigned)(seconds > 0 ? seconds : 3));
            munmap(map, (size_t)pitch * mode.vdisplay);
            rc = 0;
        }
        drmModeRmFB(fd, fb_id);
        struct drm_mode_destroy_dumb dd; memset(&dd, 0, sizeof(dd)); dd.handle = handle;
        ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
    }
    drmModeFreeConnector(conn);
    drmModeFreeResources(res);
    drmDropMaster(fd);
    close(fd);
    return rc;
}

static int cmd_write(const char *sec, const char *main_p, const char *mode, int osd_ms, int fps) {
    const char *target = CONF_PATH;
    char resolved[256];
    if (realpath(CONF_PATH, resolved)) target = resolved;
    else mkdir("/etc/koxide", 0755);

    char tmp[300], bak[300];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", target, (int)getpid());
    snprintf(bak, sizeof(bak), "%s.bak", target);

    /* 备份旧文件 */
    FILE *oldf = fopen(target, "r");
    if (oldf) {
        FILE *bf = fopen(bak, "w");
        if (bf) {
            char b[1024]; size_t n;
            while ((n = fread(b, 1, sizeof(b), oldf)) > 0) fwrite(b, 1, n, bf);
            fclose(bf);
        }
        fclose(oldf);
    }

    FILE *f = fopen(tmp, "w");
    if (!f) { perror(tmp); return 1; }
    fprintf(f, "# KoXide 副屏配置（koxide-setup 生成）\n");
    fprintf(f, "secondary_panel = %s\n", sec);
    fprintf(f, "main_panel = %s\n", main_p ? main_p : "");
    fprintf(f, "panel_mode = %s\n", mode);
    fprintf(f, "osd_ms = %d\n", osd_ms);
    fprintf(f, "capture_fps = %d\n", fps);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    if (rename(tmp, target) != 0) {
        perror("rename");
        unlink(tmp);
        return 1;
    }
    printf("written %s: main=%s secondary=%s mode=%s osd=%dms fps=%d\n",
           target, (main_p && *main_p) ? main_p : "auto", sec, mode, osd_ms, fps);
    return 0;
}

static int lookup_connector(int idx, char *out_conn, size_t cap, char *out_pref, size_t pcap) {
    out_conn[0] = 0;
    if (out_pref && pcap) snprintf(out_pref, pcap, "auto");
    int fd = open_drm_card(NULL, 0);
    if (fd < 0) return -1;
    drmModeResPtr res = drmModeGetResources(fd);
    int n = 0, ok = -1;
    for (int i = 0; res && i < res->count_connectors; i++) {
        drmModeConnectorPtr c = drmModeGetConnector(fd, res->connectors[i]);
        if (!c) continue;
        if (n == idx) {
            snprintf(out_conn, cap, "%s-%u", type_name(c->connector_type), c->connector_type_id);
            if (out_pref && pcap && c->count_modes)
                snprintf(out_pref, pcap, "%ux%u", c->modes[0].hdisplay, c->modes[0].vdisplay);
            drmModeFreeConnector(c);
            ok = 0;
            break;
        }
        n++;
        drmModeFreeConnector(c);
    }
    if (res) drmModeFreeResources(res);
    close(fd);
    return ok;
}

static int ask_int(const char *prompt, int def_val) {
    printf("%s", prompt); fflush(stdout);
    char buf[64];
    if (!fgets(buf, sizeof(buf), stdin)) return -1;
    if (buf[0] == '\n' || buf[0] == '\0') return def_val;
    return atoi(buf);
}

static int cmd_interactive(int no_start) {
    printf("KoXide 副屏配置\n");
    int was_active = (system("systemctl is-active --quiet kodi") == 0);
    if (was_active) (void)system("systemctl stop kodi >/dev/null 2>&1");

    char sec_conn[32] = "", main_conn[32] = "", pref[32] = "auto";
    for (;;) {
        if (cmd_list() != 0) goto cancel;
        int idx = ask_int("\n输入要作为副屏的编号（#，Ctrl+D 取消）：", -1);
        if (idx < 0 || lookup_connector(idx, sec_conn, sizeof(sec_conn), pref, sizeof(pref)) != 0) {
            printf("无效编号或取消\n");
            goto cancel;
        }
        (void)cmd_ping(sec_conn, idx, 3);
        int ok = ask_int("刚才闪出数字的是你要的副屏吗？[1=是 0=重选]: ", 1);
        if (ok == 1) break;
        if (ok < 0) goto cancel;
    }

    int midx = ask_int("\n输入 Kodi 主屏的编号（#，回车跳过留空）：", -2);
    if (midx >= 0) {
        if (lookup_connector(midx, main_conn, sizeof(main_conn), NULL, 0) != 0) main_conn[0] = 0;
    }

    printf("\n分辨率：默认 %s（回车=auto，或输入 WxH）\n> ", pref);
    fflush(stdout);
    char buf[32], mode[32];
    if (fgets(buf, sizeof(buf), stdin) && buf[0] != '\n' && buf[0]) {
        buf[strcspn(buf, "\r\n")] = 0;
        snprintf(mode, sizeof(mode), "%s", buf);
    } else {
        snprintf(mode, sizeof(mode), "auto");
    }

    int fps = ask_int("\n目标帧率 1-60（回车默认 30）：", 30);
    if (fps < 1 || fps > 240) fps = 30;

    int rc = cmd_write(sec_conn, main_conn, mode, 3000, fps);
    if (!no_start) {
        (void)system("systemctl start kodi >/dev/null 2>&1");
        printf("已启动 Kodi\n");
    }
    return rc;

cancel:
    if (was_active && !no_start) (void)system("systemctl start kodi >/dev/null 2>&1");
    return 1;
}

int main(int argc, char **argv) {
    int no_start = 0;
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--no-start")) no_start = 1;
    if (argc < 2) { if (isatty(0)) return cmd_interactive(no_start); return cmd_list(); }
    if (!strcmp(argv[1], "--list")) return cmd_list();
    if (!strcmp(argv[1], "--interactive") || !strcmp(argv[1], "--reconfigure")) return cmd_interactive(no_start);
    if (!strcmp(argv[1], "--ping") && argc >= 3) {
        int num = argc >= 4 ? atoi(argv[3]) : 1;
        int secs = argc >= 5 ? atoi(argv[4]) : 3;
        return cmd_ping(argv[2], num, secs);
    }
    if (!strcmp(argv[1], "--write") && argc >= 3) {
        const char *mode = "auto", *main_p = "";
        int osd = 3000, fps = 30;
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "--mode") && i + 1 < argc) mode = argv[++i];
            else if (!strcmp(argv[i], "--main") && i + 1 < argc) main_p = argv[++i];
            else if (!strcmp(argv[i], "--osd-ms") && i + 1 < argc) osd = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--fps") && i + 1 < argc) fps = atoi(argv[++i]);
        }
        return cmd_write(argv[2], main_p, mode, osd, fps);
    }
    fprintf(stderr, "usage: koxide-setup [--list | --interactive [--no-start] | --ping <conn> [num] [secs] | --write <conn> [--main <conn>] [--mode auto|WxH] [--osd-ms N] [--fps N]]\n");
    return 2;
}
