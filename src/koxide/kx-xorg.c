/* kx-xorg — xorg+lease：取得租约后把 master fd 交给 Xorg（-masterfd），零拷贝直驱 CRTC */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include "kx_lease.h"

static void logmsg(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc(10, stderr);
}

int main(int argc, char **argv) {
    const char *disp = ":1";
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--display") && i + 1 < argc) disp = argv[++i];

    int s = -1;
    for (;;) {
        s = kx_connect("xorg-lease");
        if (s >= 0) break;
        logmsg("connect failed errno=%d", errno);
        sleep(1);
    }
    struct kx_lease_info li; memset(&li, 0, sizeof(li)); li.drm_fd = -1;
    for (;;) {
        if (kx_lease_req(s, &li) == 0) break;
        logmsg("lease busy, retrying");
        sleep(1);
        if (kx_poll(s)) { close(s); s = kx_connect("xorg-lease"); if (s < 0) sleep(1); }
    }
    logmsg("lease fd=%d crtc=%u %ux%u seq=%u", li.drm_fd, li.crtc_id, li.w, li.h, li.lease_seq);

    /* fd 必须可继承：清掉 CLOEXEC */
    int flags = fcntl(li.drm_fd, F_GETFD);
    if (flags >= 0) fcntl(li.drm_fd, F_SETFD, flags & ~FD_CLOEXEC);

    char fdstr[16];
    snprintf(fdstr, sizeof(fdstr), "%d", li.drm_fd);
    /* 保持 socket 打开，便于垫片跟踪存活 */
    logmsg("exec Xorg %s -masterfd %s", disp, fdstr);
    execl("/usr/bin/Xorg", "Xorg", disp, "-masterfd", fdstr, "-noreset", "-nolisten", "tcp", (char *)NULL);
    logmsg("exec failed errno=%d", errno);
    return 1;
}
