/* kx-xorg — xorg+lease：取得租约后 fork/exec Xorg(-masterfd)；切走时 Xorg 退出，切回时自动重启 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/wait.h>
#include "kx_lease.h"

static void logmsg(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc(10, stderr);
}

int main(int argc, char **argv) {
    const char *disp = ":1";
    const char *aname = "xorg-lease";
    for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "--name")) aname = argv[i + 1];
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--display") && i + 1 < argc) disp = argv[++i];

    int s = -1;
    for (;;) {
        if (s < 0) {
            s = kx_connect(aname);
            if (s < 0) { logmsg("connect failed errno=%d", errno); sleep(1); continue; }
        }
        struct kx_lease_info li; memset(&li, 0, sizeof(li)); li.drm_fd = -1;
        kx_push_target = &li;
        int lr = kx_lease_req(s, &li);
        if (lr != 0) {
            /* 待命：阻塞等 RESUME 或推送来的租约 */
            int wr = kx_wait_resume(s, 30000);
            kx_push_target = NULL;
            if (wr == 2) { /* 已收到推送的 lease，li 已填好 */ }
            else { if (wr < 0) { close(s); s = -1; } continue; }
        } else kx_push_target = NULL;
        logmsg("lease fd=%d crtc=%u %ux%u seq=%u", li.drm_fd, li.crtc_id, li.w, li.h, li.lease_seq);

        int flags = fcntl(li.drm_fd, F_GETFD);
        if (flags >= 0) fcntl(li.drm_fd, F_SETFD, flags & ~FD_CLOEXEC);

        char fdstr[16];
        snprintf(fdstr, sizeof(fdstr), "%d", li.drm_fd);
        pid_t pid = fork();
        if (pid == 0) {
            execl("/usr/bin/Xorg", "Xorg", disp, "-masterfd", fdstr, "-noreset", "-nolisten", "tcp", (char *)NULL);
            logmsg("exec Xorg failed errno=%d", errno);
            _exit(127);
        }
        logmsg("Xorg started pid=%d on %s", (int)pid, disp);

        for (;;) {
            int st = 0;
            pid_t w = waitpid(pid, &st, WNOHANG);
            if (w == pid) { logmsg("Xorg exited status=%d", st); break; }
            if (kx_poll(s)) {
                logmsg("lease revoked -> stop Xorg");
                kill(pid, SIGTERM);
                waitpid(pid, &st, 0);
                break;   /* 保持连接，下一个循环继续申请 */
            }
            usleep(200000);
        }
        if (li.drm_fd >= 0) close(li.drm_fd);
        sleep(1);
    }
}
