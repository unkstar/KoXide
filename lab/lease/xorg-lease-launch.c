/* xorg-lease-launch —— 接收 lease fd 后 exec Xorg -masterfd，验证路线 A */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>

int main(int argc, char **argv) {
    const char *disp = (argc > 1) ? argv[1] : ":91";
    int s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, "/opt/panel/lease.sock", sizeof(sa.sun_path) - 1);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect"); return 1; }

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

    int tfd = fcntl(fd, F_DUPFD, 3);
    if (tfd < 0) { perror("dup"); return 3; }
    fcntl(tfd, F_SETFD, 0);
    printf("exec Xorg %s -masterfd %d\n", disp, tfd);
    fflush(stdout);

    char fdbuf[16];
    snprintf(fdbuf, sizeof(fdbuf), "%d", tfd);
    execl("/usr/lib/xorg/Xorg", "Xorg", disp, "-masterfd", fdbuf,
          "-config", "/opt/panel/xorg-lease.conf", "-nolisten", "tcp",
          "-novtswitch", "-sharevts", "-noreset", "-ac", (char *)NULL);
    perror("exec Xorg");
    return 4;
}
