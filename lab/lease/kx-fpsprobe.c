/* kx-fpsprobe — 统计某个 X display 的根窗口 damage 频率 */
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
    if (!dpy) { printf("cannot open %s\n", disp); fflush(stdout); return 1; }
    printf("opened %s\n", disp); fflush(stdout);
    int ev = 0, er = 0;
    if (!XDamageQueryExtension(dpy, &ev, &er)) { printf("no XDamage\n"); fflush(stdout); return 1; }
    Window root = DefaultRootWindow(dpy);
    Damage dmg = XDamageCreate(dpy, root, XDamageReportNonEmpty);
    XSync(dpy, False);
    printf("watching root, dmg_event=%d\n", ev); fflush(stdout);
    unsigned long t0 = now_ms(), last = t0;
    unsigned long wins = 0, total = 0;
    while (now_ms() - t0 < (unsigned long)secs * 1000) {
        while (XPending(dpy)) {
            XEvent e; XNextEvent(dpy, &e);
            if (e.type == ev + XDamageNotify) { wins++; total++; XDamageSubtract(dpy, dmg, None, None); }
        }
        usleep(1000);
        if (now_ms() - last >= 1000) { printf("%lu fps\n", wins); fflush(stdout); wins = 0; last += 1000; }
    }
    printf("total=%lu in %ds\n", total, secs); fflush(stdout);
    return 0;
}
