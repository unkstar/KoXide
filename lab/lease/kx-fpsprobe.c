/* kx-fpsprobe — 统计某个 X display 的根窗口 damage 频率（用于无 flip 计数器的后端测速） */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <X11/Xlib.h>
#include <X11/extensions/Xdamage.h>

static unsigned long now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

int main(int argc, char **argv) {
    const char *disp = ":1";
    int secs = 8;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--display") && i + 1 < argc) disp = argv[++i];
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) secs = atoi(argv[++i]);
    }
    Display *dpy = XOpenDisplay(disp);
    if (!dpy) { fprintf(stderr, "cannot open %s\n", disp); return 1; }
    int ev = 0, er = 0;
    if (!XDamageQueryExtension(dpy, &ev, &er)) { fprintf(stderr, "no XDamage\n"); return 1; }
    Window root = DefaultRootWindow(dpy);
    Damage dmg = XDamageCreate(dpy, root, XDamageReportNonEmpty);
    XSync(dpy, False);
    unsigned long t0 = now_ms(), last = t0, wins = 0;
    unsigned long total = 0;
    while (now_ms() - t0 < (unsigned long)secs * 1000) {
        XEvent e;
        if (XCheckTypedWindowEvent(dpy, root, ev + XDamageNotify, &e) || XPending(dpy)) {
            XNextEvent(dpy, &e);
            if (e.type == ev + XDamageNotify) { wins++; total++; XDamageSubtract(dpy, dmg, None, None); }
        } else usleep(2000);
        if (now_ms() - last >= 1000) { printf("%lu fps\n", wins); fflush(stdout); wins = 0; last = now_ms(); }
    }
    printf("total=%lu in %ds\n", total, secs);
    return 0;
}
