/* koxide-setup — 副屏配置工具：自动发现 DRM 卡 / 全屏同时亮号识别 / 原子写入 panel.conf */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <linux/magic.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm/drm_mode.h>
#include "koxide_text.h"

#define CONF_PATH "/etc/koxide/panel.conf"
#define MAX_SCREENS 8

static int open_drm_card(char *out_path, size_t cap) {
    const char *env_card = getenv("KOXIDE_DRM_CARD");
    if (env_card && *env_card) {
        int fd = open(env_card, O_RDWR | O_CLOEXEC);
        if (fd >= 0) {
            if (out_path) snprintf(out_path, cap, "%s", env_card);
            return fd;
        }
    }
    int best_fd = -1, best_conn = -1;
    char best_path[32] = "";
    for (int i = 0; i < 8; i++) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/dri/card%d", i);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        drmModeResPtr res = drmModeGetResources(fd);
        int connected = 0;
        if (res && res->count_connectors > 0) {
            for (int k = 0; k < res->count_connectors; k++) {
                drmModeConnectorPtr c = drmModeGetConnector(fd, res->connectors[k]);
                if (c && c->connection == DRM_MODE_CONNECTED && c->count_modes > 0) connected++;
                if (c) drmModeFreeConnector(c);
            }
            if (connected > best_conn) {
                if (best_fd >= 0) close(best_fd);
                best_fd = fd; best_conn = connected;
                snprintf(best_path, sizeof(best_path), "%s", path);
                drmModeFreeResources(res);
                continue;
            }
        }
        if (res) drmModeFreeResources(res);
        close(fd);
    }
    if (best_fd >= 0 && out_path) snprintf(out_path, cap, "%s", best_path);
    return best_fd;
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

static void draw_str(unsigned char *fb, uint32_t w, uint32_t h, uint32_t pitch,
                     int x0, int y0, int scale, const char *s,
                     unsigned char r, unsigned char g, unsigned char b) {
    if (scale < 1) scale = 1;
    int cx = x0;
    for (const char *p = s; *p; p++) {
        int idx = kx_font_index(*p);
        for (int row = 0; row < 7; row++) {
            unsigned char bits = kx_font[idx][row];
            for (int col = 0; col < 5; col++) {
                if (!(bits & (0x10 >> col))) continue;
                for (int sy = 0; sy < scale; sy++)
                    for (int sx = 0; sx < scale; sx++) {
                        int x = cx + col * scale + sx, y = y0 + row * scale + sy;
                        if (x < 0 || y < 0 || x >= (int)w || y >= (int)h) continue;
                        unsigned char *q = fb + (size_t)y * pitch + (size_t)x * 4;
                        q[0] = b; q[1] = g; q[2] = r; q[3] = 255;
                    }
            }
        }
        cx += 6 * scale;
    }
}

static void draw_id_card(unsigned char *fb, uint32_t w, uint32_t h, uint32_t pitch,
                         int num, const char *subtitle) {
    for (uint32_t y = 0; y < h; y++)
        memset(fb + (size_t)y * pitch, 0x18, (size_t)w * 4);
    char s[16];
    snprintf(s, sizeof(s), "%d", num);
    int scale = (int)h / 14;
    if (scale < 4) scale = 4;
    int tw = kx_text_width(s, scale), th = 7 * scale;
    int x0 = ((int)w - tw) / 2, y0 = ((int)h - th) / 2 - (int)h / 12;
    draw_str(fb, w, h, pitch, x0, y0, scale, s, 255, 255, 255);
    if (subtitle && *subtitle) {
        int s2 = (int)h / 90;
        if (s2 < 2) s2 = 2;
        int sw = kx_text_width(subtitle, s2);
        draw_str(fb, w, h, pitch, ((int)w - sw) / 2, y0 + th + s2 * 8, s2, subtitle, 180, 220, 255);
    }
}

struct lit_screen {
    int num;
    char conn_name[32];
    char edid[64];
    char pref_mode[32];
    uint32_t conn_id, crtc_id, fb_id, handle, pitch, height;
    void *map;
};

struct lit_session {
    int fd;
    int count;
    struct lit_screen scr[MAX_SCREENS];
};

static int light_all_screens(struct lit_session *ls) {
    memset(ls, 0, sizeof(*ls));
    ls->fd = open_drm_card(NULL, 0);
    if (ls->fd < 0) { perror("open /dev/dri/card*"); return -1; }
    if (drmSetMaster(ls->fd) != 0) {
        fprintf(stderr, "drmSetMaster failed (Kodi still running?)\n");
        close(ls->fd); ls->fd = -1;
        return -1;
    }
    drmModeResPtr res = drmModeGetResources(ls->fd);
    if (!res) { drmDropMaster(ls->fd); close(ls->fd); ls->fd = -1; return -1; }

    uint32_t used_crtc_mask = 0;
    for (int i = 0; i < res->count_connectors && ls->count < MAX_SCREENS; i++) {
        drmModeConnectorPtr c = drmModeGetConnector(ls->fd, res->connectors[i]);
        if (!c) continue;
        if (c->connection != DRM_MODE_CONNECTED || c->count_modes == 0) {
            drmModeFreeConnector(c);
            continue;
        }
        drmModeEncoderPtr enc = c->encoder_id ? drmModeGetEncoder(ls->fd, c->encoder_id) : NULL;
        uint32_t crtc = 0; int chosen_k = -1;
        for (int k = 0; k < res->count_crtcs && k < 32; k++) {
            if (used_crtc_mask & (1u << k)) continue;
            if (!enc || (enc->possible_crtcs & (1u << k))) { crtc = res->crtcs[k]; chosen_k = k; break; }
        }
        if (enc) drmModeFreeEncoder(enc);
        if (!crtc) { drmModeFreeConnector(c); continue; }

        drmModeModeInfo mode = c->modes[0];
        uint32_t handle = 0, pitch = 0, fb = 0; uint64_t size = 0;
        if (drmModeCreateDumbBuffer(ls->fd, mode.hdisplay, mode.vdisplay, 32, 0, &handle, &pitch, &size) != 0) {
            drmModeFreeConnector(c); continue;
        }
        if (drmModeAddFB(ls->fd, mode.hdisplay, mode.vdisplay, 24, 32, pitch, handle, &fb) != 0) {
            struct drm_mode_destroy_dumb dd; memset(&dd, 0, sizeof(dd)); dd.handle = handle;
            ioctl(ls->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
            drmModeFreeConnector(c); continue;
        }
        uint64_t off = 0; void *map = NULL;
        if (drmModeMapDumbBuffer(ls->fd, handle, &off) == 0)
            map = mmap(NULL, (size_t)pitch * mode.vdisplay, PROT_READ | PROT_WRITE, MAP_SHARED, ls->fd, (off_t)off);
        if (!map || map == MAP_FAILED) {
            drmModeRmFB(ls->fd, fb);
            struct drm_mode_destroy_dumb dd; memset(&dd, 0, sizeof(dd)); dd.handle = handle;
            ioctl(ls->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
            drmModeFreeConnector(c); continue;
        }

        struct lit_screen *s = &ls->scr[ls->count];
        s->num = ls->count + 1;
        snprintf(s->conn_name, sizeof(s->conn_name), "%s-%u", type_name(c->connector_type), c->connector_type_id);
        edid_name(ls->fd, c, s->edid, sizeof(s->edid));
        snprintf(s->pref_mode, sizeof(s->pref_mode), "%ux%u", mode.hdisplay, mode.vdisplay);
        s->conn_id = c->connector_id; s->crtc_id = crtc; s->fb_id = fb;
        s->handle = handle; s->pitch = pitch; s->height = mode.vdisplay; s->map = map;

        char sub[96];
        snprintf(sub, sizeof(sub), "%s  %ux%u", s->conn_name, mode.hdisplay, mode.vdisplay);
        draw_id_card((unsigned char *)map, mode.hdisplay, mode.vdisplay, pitch, s->num, sub);

        if (drmModeSetCrtc(ls->fd, crtc, fb, 0, 0, &c->connector_id, 1, &mode) == 0) {
            used_crtc_mask |= (1u << chosen_k);
            ls->count++;
        } else {
            munmap(map, (size_t)pitch * mode.vdisplay);
            drmModeRmFB(ls->fd, fb);
            struct drm_mode_destroy_dumb dd; memset(&dd, 0, sizeof(dd)); dd.handle = handle;
            ioctl(ls->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
        }
        drmModeFreeConnector(c);
    }
    drmModeFreeResources(res);
    return ls->count > 0 ? 0 : -1;
}

static void unlight_all_screens(struct lit_session *ls) {
    if (ls->fd < 0) return;
    for (int i = 0; i < ls->count; i++) {
        struct lit_screen *s = &ls->scr[i];
        if (s->map) munmap(s->map, (size_t)s->pitch * s->height);
        if (s->fb_id) drmModeRmFB(ls->fd, s->fb_id);
        if (s->handle) {
            struct drm_mode_destroy_dumb dd; memset(&dd, 0, sizeof(dd)); dd.handle = s->handle;
            ioctl(ls->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
        }
    }
    drmDropMaster(ls->fd);
    close(ls->fd);
    ls->fd = -1;
    ls->count = 0;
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

static int cmd_identify(int seconds) {
    struct lit_session ls;
    if (light_all_screens(&ls) != 0) {
        fprintf(stderr, "未检测到可点亮的已连接屏幕\n");
        return 1;
    }
    printf("已在全部 %d 块屏幕上同时显示编号（持续 %ds）：\n", ls.count, seconds);
    for (int i = 0; i < ls.count; i++) {
        printf("  [%d] %-10s %-16s %s\n", ls.scr[i].num, ls.scr[i].conn_name,
               ls.scr[i].edid[0] ? ls.scr[i].edid : "-", ls.scr[i].pref_mode);
    }
    sleep((unsigned)(seconds > 0 ? seconds : 5));
    unlight_all_screens(&ls);
    return 0;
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
            char sub[96];
            snprintf(sub, sizeof(sub), "%s  %ux%u", conn_name, mode.hdisplay, mode.vdisplay);
            draw_id_card((unsigned char *)map, mode.hdisplay, mode.vdisplay, pitch, num, sub);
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

static int is_volatile_fs(const char *path) {
    struct statfs sf;
    if (statfs(path, &sf) != 0) return 0;
    return (unsigned long)sf.f_type == (unsigned long)TMPFS_MAGIC ||
           (unsigned long)sf.f_type == (unsigned long)RAMFS_MAGIC;
}

static int cmd_write(const char *sec, const char *main_p, const char *mode, int osd_ms, int fps) {
    const char *target = CONF_PATH;
    char resolved[256];
    int link_from_shared = 0;
    int shared_volatile = (access("/opt/panel", F_OK) == 0 && is_volatile_fs("/opt/panel"));
    if (shared_volatile) {
        fprintf(stderr, "WARN: /opt/panel 位于易失内存盘 (tmpfs/ramfs)，将直接写入持久化路径 %s\n", CONF_PATH);
        mkdir("/etc/koxide", 0755);
        struct stat lst;
        if (lstat(CONF_PATH, &lst) == 0 && S_ISLNK(lst.st_mode)) unlink(CONF_PATH);
        target = CONF_PATH;
    } else if (realpath(CONF_PATH, resolved)) {
        target = resolved;
    } else if (access("/opt/panel", W_OK) == 0) {
        target = "/opt/panel/panel.conf";
        link_from_shared = 1;
        mkdir("/etc/koxide", 0755);
    } else {
        mkdir("/etc/koxide", 0755);
    }

    char tmp[300], bak[300];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", target, (int)getpid());
    snprintf(bak, sizeof(bak), "%s.bak", target);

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
    if (link_from_shared) {
        unlink(CONF_PATH);
        (void)symlink(target, CONF_PATH);
    }
    printf("written %s: main=%s secondary=%s mode=%s osd=%dms fps=%d\n",
           target, (main_p && *main_p) ? main_p : "auto", sec, mode, osd_ms, fps);
    return 0;
}

static int ask_int(const char *prompt, int def_val) {
    printf("%s", prompt); fflush(stdout);
    char buf[64];
    if (!fgets(buf, sizeof(buf), stdin)) return -999;
    if (buf[0] == '\n' || buf[0] == '\r' || buf[0] == '\0') return def_val;
    return atoi(buf);
}

static int cmd_interactive(int no_start) {
    printf("KoXide 交互式屏幕配置\n");
    int was_active = (system("systemctl is-active --quiet kodi") == 0);
    if (was_active) {
        printf("正在临时停止 Kodi 以点亮所有屏幕...\n");
        (void)system("systemctl stop kodi >/dev/null 2>&1");
        sleep(1);
    }

    struct lit_session ls;
    if (light_all_screens(&ls) != 0) {
        fprintf(stderr, "未检测到已连接的显示输出\n");
        if (was_active && !no_start) (void)system("systemctl start kodi >/dev/null 2>&1");
        return 1;
    }

    printf("\n已同时在所有 %d 块屏幕上显示大号编号，请直接抬头查看每块屏上的数字：\n", ls.count);
    for (int i = 0; i < ls.count; i++) {
        printf("  [%d] %-10s %-16s %s\n", ls.scr[i].num, ls.scr[i].conn_name,
               ls.scr[i].edid[0] ? ls.scr[i].edid : "-", ls.scr[i].pref_mode);
    }

    int sec_num = -1, main_num = 0;
    for (;;) {
        sec_num = ask_int("\n输入【副屏（面板）】上显示的编号（Ctrl+D 取消）：", -1);
        if (sec_num == -999) goto cancel;
        if (sec_num >= 1 && sec_num <= ls.count) break;
        printf("请输入 1–%d 之间的编号\n", ls.count);
    }
    if (ls.count >= 2) {
        int def_main = (ls.count == 2) ? (sec_num == 1 ? 2 : 1) : 0;
        char pr[96];
        if (def_main) snprintf(pr, sizeof(pr), "输入【Kodi 主屏（电视）】的编号（回车默认 %d，0=留空）：", def_main);
        else snprintf(pr, sizeof(pr), "输入【Kodi 主屏（电视）】的编号（回车跳过）：");
        main_num = ask_int(pr, def_main);
        if (main_num == -999) goto cancel;
        if (main_num == sec_num || main_num < 1 || main_num > ls.count) main_num = 0;
    }

    char sec_conn[32], main_conn[32] = "", pref[32];
    snprintf(sec_conn, sizeof(sec_conn), "%s", ls.scr[sec_num - 1].conn_name);
    snprintf(pref, sizeof(pref), "%s", ls.scr[sec_num - 1].pref_mode);
    if (main_num >= 1) snprintf(main_conn, sizeof(main_conn), "%s", ls.scr[main_num - 1].conn_name);

    unlight_all_screens(&ls);

    printf("\n副屏分辨率：默认 %s（回车=auto，或输入 WxH）\n> ", pref);
    fflush(stdout);
    char buf[32], mode[32];
    if (fgets(buf, sizeof(buf), stdin) && buf[0] != '\n' && buf[0] != '\r' && buf[0]) {
        buf[strcspn(buf, "\r\n")] = 0;
        snprintf(mode, sizeof(mode), "%s", buf);
    } else {
        snprintf(mode, sizeof(mode), "auto");
    }

    int fps = ask_int("目标帧率 1–60（回车默认 60）：", 60);
    if (fps == -999) goto cancel_unlit;
    if (fps < 1 || fps > 240) fps = 60;

    int rc = cmd_write(sec_conn, main_conn, mode, 3000, fps);
    if (!no_start) {
        (void)system("systemctl start kodi >/dev/null 2>&1");
        printf("已重新启动 Kodi\n");
    }
    return rc;

cancel:
    unlight_all_screens(&ls);
cancel_unlit:
    printf("\n已取消，未修改配置\n");
    if (was_active && !no_start) (void)system("systemctl start kodi >/dev/null 2>&1");
    return 1;
}

int main(int argc, char **argv) {
    int no_start = 0;
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--no-start")) no_start = 1;
    if (argc < 2) { if (isatty(0)) return cmd_interactive(no_start); return cmd_list(); }
    if (!strcmp(argv[1], "--list")) return cmd_list();
    if (!strcmp(argv[1], "--identify")) {
        int secs = argc >= 3 ? atoi(argv[2]) : 5;
        return cmd_identify(secs);
    }
    if (!strcmp(argv[1], "--interactive") || !strcmp(argv[1], "--reconfigure")) return cmd_interactive(no_start);
    if (!strcmp(argv[1], "--ping") && argc >= 3) {
        int num = argc >= 4 ? atoi(argv[3]) : 1;
        int secs = argc >= 5 ? atoi(argv[4]) : 3;
        return cmd_ping(argv[2], num, secs);
    }
    if (!strcmp(argv[1], "--write") && argc >= 3) {
        const char *mode = "auto", *main_p = "";
        int osd = 3000, fps = 60;
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "--mode") && i + 1 < argc) mode = argv[++i];
            else if (!strcmp(argv[i], "--main") && i + 1 < argc) main_p = argv[++i];
            else if (!strcmp(argv[i], "--osd-ms") && i + 1 < argc) osd = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--fps") && i + 1 < argc) fps = atoi(argv[++i]);
        }
        return cmd_write(argv[2], main_p, mode, osd, fps);
    }
    fprintf(stderr, "usage: koxide-setup [--list | --identify [secs] | --interactive [--no-start] | --ping <conn> [num] [secs] | --write <conn> [--main <conn>] [--mode auto|WxH] [--osd-ms N] [--fps N]]\n");
    return 2;
}
