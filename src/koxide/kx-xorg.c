/* kx-xorg — xorg+lease（会话丢失型）：取得租约后 fork/exec Xorg(-masterfd)；切走时停 Xorg，切回时自动重启 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include "kx_lease.h"

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig) { (void)sig; g_stop = 1; }

static void logmsg(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc('\n', stderr);
}

static void stop_child(pid_t pid) {
    if (pid <= 0) return;
    kill(pid, SIGTERM);
    for (int i = 0; i < 30; i++) {
        int st = 0;
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid || (w < 0 && errno == ECHILD)) return;
        usleep(100000);
    }
    logmsg("Xorg pid=%d did not exit on SIGTERM, sending SIGKILL", (int)pid);
    kill(pid, SIGKILL);
    int st = 0;
    (void)waitpid(pid, &st, 0);
}

int main(int argc, char **argv) {
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    signal(SIGPIPE, SIG_IGN);

    const char *disp = ":1";
    const char *aname = "xorg-lease";
    for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "--name")) aname = argv[i + 1];
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--display") && i + 1 < argc) disp = argv[++i];

    const char *dnum = (disp[0] == ':') ? disp + 1 : disp;
    char xsock[64];
    snprintf(xsock, sizeof(xsock), "/tmp/.X11-unix/X%s", dnum);

    int s = -1;
    uint32_t seq_sent = 0;

    while (!g_stop) {
        if (s < 0) {
            /* xorg+lease 为会话丢失型后端，不设置 KXP_CAP_SESSION_PRESERVING */
            s = kx_connect_caps(aname, KXP_CAP_DIRECT_DRM);
            if (s < 0) { logmsg("connect failed errno=%d", errno); sleep(1); continue; }
            logmsg("connected fd=%d (direct-drm, non-preserving)", s);
        }

        if (kx_bg) {
            int wr = kx_wait_resume(s, 30000);
            if (wr < 0) { close(s); s = -1; continue; }
        }

        struct kx_lease_info li; memset(&li, 0, sizeof(li)); li.drm_fd = -1;
        int lr = kx_lease_req(s, &li);
        if (lr == -2) { close(s); s = -1; sleep(1); continue; }
        if (lr != 0) {
            int wr = kx_wait_resume(s, 30000);
            if (wr < 0) { close(s); s = -1; }
            continue;
        }
        logmsg("lease fd=%d crtc=%u %ux%u seq=%u", li.drm_fd, li.crtc_id, li.w, li.h, li.lease_seq);

        int flags = fcntl(li.drm_fd, F_GETFD);
        if (flags >= 0) fcntl(li.drm_fd, F_SETFD, flags & ~FD_CLOEXEC);

        char fdstr[16];
        snprintf(fdstr, sizeof(fdstr), "%d", li.drm_fd);
        pid_t pid = fork();
        if (pid < 0) {
            logmsg("fork failed errno=%d", errno);
            close(li.drm_fd);
            sleep(1);
            continue;
        }
        if (pid == 0) {
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            execl("/usr/bin/Xorg", "Xorg", disp, "-masterfd", fdstr, "-noreset", "-nolisten", "tcp", (char *)NULL);
            logmsg("exec Xorg failed errno=%d", errno);
            _exit(127);
        }
        logmsg("Xorg started pid=%d on %s", (int)pid, disp);

        int reported_first = 0;
        int disconnected = 0;
        while (!g_stop) {
            int st = 0;
            pid_t w = waitpid(pid, &st, WNOHANG);
            if (w == pid) {
                logmsg("Xorg exited status=%d", st);
                pid = -1;
                break;
            }
            if (!reported_first) {
                struct stat xst;
                if (stat(xsock, &xst) == 0 && S_ISSOCK(xst.st_mode)) {
                    reported_first = 1;
                    seq_sent++;
                    struct kxp_first f; memset(&f, 0, sizeof(f));
                    f.panel_id = 0; f.lease_seq = li.lease_seq; f.frame_seq = seq_sent;
                    (void)kxp_send(s, KXP_FIRST_FRAME, 3, &f, sizeof(f), -1);
                }
            }
            int kp = kx_poll_ex(s, seq_sent);
            if (kp < 0) {
                logmsg("control socket closed -> stop Xorg");
                disconnected = 1;
                stop_child(pid);
                pid = -1;
                break;
            }
            if (kp > 0) {
                logmsg("lease revoked/paused -> stop Xorg (保持连接，回待命)");
                stop_child(pid);
                pid = -1;
                break;
            }
            usleep(100000);
        }

        if (pid > 0) stop_child(pid);
        if (li.drm_fd >= 0) close(li.drm_fd);
        if (disconnected) { close(s); s = -1; }
        if (!g_stop && !kx_bg) sleep(1);
    }

    if (s >= 0) close(s);
    return 0;
}
