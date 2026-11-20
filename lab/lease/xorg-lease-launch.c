/* xorg-lease-launch —— 取 lease、fork Xorg、盯通道；Kodi 重启则退出让 systemd 拉起 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <stdint.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <sys/stat.h>

static int connect_lease(void) {
    for (int i = 0; i < 90; i++) {
        int s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
        struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
        strncpy(sa.sun_path, "/opt/panel/lease.sock", sizeof(sa.sun_path) - 1);
        if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) == 0) return s;
        close(s);
        sleep(2);
    }
    return -1;
}

int main(int argc, char **argv) {
    const char *disp = (argc > 1) ? argv[1] : ":91";
    int s = connect_lease();
    if (s < 0) { fprintf(stderr, "lease socket unavailable\n"); return 1; }
    if (write(s, "LEASE\n", 6) < 0) { perror("write"); return 1; }
    uint32_t hdr[4] = {0};
    char cbuf[CMSG_SPACE(sizeof(int))];
    struct msghdr msg; memset(&msg, 0, sizeof(msg));
    struct iovec io = { .iov_base = hdr, .iov_len = sizeof(hdr) };
    msg.msg_iov = &io; msg.msg_iovlen = 1;
    msg.msg_control = cbuf; msg.msg_controllen = sizeof(cbuf);
    if (recvmsg(s, &msg, 0) < 0) { perror("recvmsg"); return 1; }
    int fd = -1;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm))
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS)
            memcpy(&fd, CMSG_DATA(cm), sizeof(int));
    if (fd < 0) return 2;
    fprintf(stderr, "lease fd=%d conn=%u crtc=%u\n", fd, hdr[0], hdr[1]);

    pid_t pid = fork();
    if (pid < 0) { perror("fork"); return 3; }
    if (pid == 0) {
        int tfd = fcntl(fd, F_DUPFD, 3);
        if (tfd < 0) { perror("dup"); _exit(3); }
        fcntl(tfd, F_SETFD, 0);
        char fdbuf[16]; snprintf(fdbuf, sizeof(fdbuf), "%d", tfd);
        execl("/usr/lib/xorg/Xorg", "Xorg", disp, "-masterfd", fdbuf,
              "-config", "/opt/panel/xorg-lease.conf", "-nolisten", "tcp",
              "-novtswitch", "-sharevts", "-noreset", "-ac", (char *)NULL);
        perror("exec Xorg"); _exit(4);
    }
    struct stat st0;
    if (stat("/opt/panel/lease.sock", &st0) != 0) { st0.st_ino = 0; }
    for (;;) {
        struct stat st1;
        if (stat("/opt/panel/lease.sock", &st1) != 0 || st1.st_ino != st0.st_ino) {
            fprintf(stderr, "lease socket changed (shim restart)\n");
            break;
        }
        fd_set rf; FD_ZERO(&rf); FD_SET(s, &rf);
        struct timeval tv = {1, 0};
        int r = select(s + 1, &rf, NULL, NULL, &tv);
        if (r < 0 && errno != EINTR) break;
        if (r > 0) {
            char b; ssize_t n = recv(s, &b, 1, MSG_DONTWAIT);
            if (n <= 0) { fprintf(stderr, "lease channel closed (kodi restart?)\n"); break; }
        }
        int st;
        if (waitpid(pid, &st, WNOHANG) == pid) { fprintf(stderr, "xorg exited status=%d\n", st); close(s); return 0; }
    }
    fprintf(stderr, "killing Xorg, exiting for restart\n");
    kill(pid, SIGTERM);
    for (int i = 0; i < 20; i++) { if (waitpid(pid, NULL, WNOHANG) == pid) break; usleep(100000); }
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
    close(s);
    return 1;
}
