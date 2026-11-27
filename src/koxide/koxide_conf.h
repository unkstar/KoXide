/* koxide_conf.h — /etc/koxide/panel.conf 简单键值解析 */
#ifndef KOXIDE_CONF_H
#define KOXIDE_CONF_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define KX_CONF_PATH "/etc/koxide/panel.conf"

struct koxide_conf {
    char secondary_panel[64];   /* 连接器名 HDMI-A-1 等，空=自动 */
    char main_panel[64];
    char panel_mode[32];        /* auto 或 WxH */
    int  osd_ms;
    int  capture_fps;
    int  hotplug_poll_ms;
    int  pause_timeout_ms;
    int  grant_timeout_ms;
    int  no_signal_ms;
    int  loaded;
};

static inline void kx_conf_trim(char *s) {
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
}

static inline void kx_conf_load(struct koxide_conf *c, const char *path) {
    memset(c, 0, sizeof(*c));
    c->osd_ms = 3000;
    c->capture_fps = 30;
    c->hotplug_poll_ms = 2000;
    c->pause_timeout_ms = 3000;
    c->grant_timeout_ms = 10000;
    c->no_signal_ms = 5000;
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
        else if (!strcmp(k, "osd_ms")) { int val = atoi(v); if (val >= 0) c->osd_ms = val; }
        else if (!strcmp(k, "capture_fps")) { int val = atoi(v); if (val >= 1 && val <= 240) c->capture_fps = val; }
        else if (!strcmp(k, "hotplug_poll_ms")) { int val = atoi(v); if (val >= 500) c->hotplug_poll_ms = val; }
        else if (!strcmp(k, "pause_timeout_ms")) { int val = atoi(v); if (val >= 500 && val <= 30000) c->pause_timeout_ms = val; }
        else if (!strcmp(k, "grant_timeout_ms")) { int val = atoi(v); if (val >= 1000 && val <= 30000) c->grant_timeout_ms = val; }
        else if (!strcmp(k, "no_signal_ms")) { int val = atoi(v); if (val >= 0 && val <= 30000) c->no_signal_ms = val; }
    }
    fclose(f);
    c->loaded = 1;
}

#endif
