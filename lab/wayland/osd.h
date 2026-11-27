#ifndef KOXIDE_OSD_H
#define KOXIDE_OSD_H
#include <wayland-client.h>
void osd_init(struct wl_display *dpy, struct wl_output *out);
void osd_show(const char *text, int duration_ms);
void osd_tick(void);
#endif
