/* koxide_conf.h — /etc/koxide/panel.conf 简单键值解析 */
#ifndef KOXIDE_CONF_H
#define KOXIDE_CONF_H

#include <stdio.h>
#include <string.h>
#include <ctype.h>

#define KX_CONF_PATH "/etc/koxide/panel.conf"

struct koxide_conf {
    char secondary_panel[64];   /* 连接器名 HDMI-A-1 或显示器名，空=自动 */
    char main_panel[64];
    char panel_mode[32];        /* auto 或 WxH */
    int  osd_ms;
    int  capture_fps;
    int  loaded;
};

static void kx_conf_trim(char *s) {
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
}

static void kx_conf_load(struct koxide_conf *c, const char *path) {
    memset(c, 0, sizeof(*c));
    c->osd_ms = 3000;
    c->capture_fps = 60;
    strcpy(c->panel_mode, "auto");
    FILE *f = fopen(path ? path : KX_CONF_PATH, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = line, *v = eq + 1;
        kx_conf_trim(k); kx_conf_trim(v);
        if (!strcmp(k, "secondary_panel")) snprintf(c->secondary_panel, sizeof(c->secondary_panel), "%s", v);
        else if (!strcmp(k, "main_panel")) snprintf(c->main_panel, sizeof(c->main_panel), "%s", v);
        else if (!strcmp(k, "panel_mode")) snprintf(c->panel_mode, sizeof(c->panel_mode), "%s", v);
        else if (!strcmp(k, "osd_ms")) c->osd_ms = atoi(v);
        else if (!strcmp(k, "capture_fps")) c->capture_fps = atoi(v);
    }
    fclose(f);
    c->loaded = 1;
}

#endif
