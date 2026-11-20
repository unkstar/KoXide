/* xvfb-memfd —— 让 Xvfb 把 framebuffer 建在外部传入的 sealed memfd 上 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>

int main(int argc, char **argv) {
    const char *disp = (argc > 1) ? argv[1] : ":97";
    int w = 2048, h = 1536;
    size_t sz = (size_t)w * h * 4;
    int mfd = memfd_create("xvfb-screen", MFD_ALLOW_SEALING | MFD_CLOEXEC);
    if (mfd < 0) { perror("memfd"); return 1; }
    if (ftruncate(mfd, (off_t)sz)) { perror("ftruncate"); return 1; }
    void *m = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
    if (m == MAP_FAILED) { perror("mmap"); return 1; }
    memset(m, 0x22, sz);
    if (fcntl(mfd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW)) { perror("seal"); }

    /* 让 Xvfb 继承 fd 3 = memfd */
    int f3 = fcntl(mfd, F_DUPFD, 3);
    if (f3 > 3) { dup2(f3, 3); close(f3); }
    fcntl(3, F_SETFD, 0);

    /* fbdir 目录 + 指向 /proc/self/fd/3 的符号链接 */
    system("mkdir -p /dev/shm/xvfbfb && rm -f /dev/shm/xvfbfb/Xvfb_screen0");
    if (symlink("/proc/self/fd/3", "/dev/shm/xvfbfb/Xvfb_screen0")) { perror("symlink"); }

    pid_t pid = fork();
    if (pid == 0) {
        execl("/usr/bin/Xvfb", "Xvfb", disp, "-screen", "0", "2048x1536x24",
              "-fbdir", "/dev/shm/xvfbfb", "-nolisten", "tcp", "-ac", (char *)NULL);
        perror("exec Xvfb"); _exit(1);
    }
    sleep(3);
    printf("memfd=%d content[0..3]=%02x %02x %02x %02x (0x22 表示 Xvfb 还没画)\n",
           mfd, ((unsigned char *)m)[0], ((unsigned char *)m)[1], ((unsigned char *)m)[2], ((unsigned char *)m)[3]);
    printf("xvfb pid=%d 存活=%d\n", pid, (waitpid(pid, NULL, WNOHANG) == 0));
    sleep(2);
    printf("after 5s content[0..3]=%02x %02x %02x %02x\n",
           ((unsigned char *)m)[0], ((unsigned char *)m)[1], ((unsigned char *)m)[2], ((unsigned char *)m)[3]);
    kill(pid, SIGTERM);
    return 0;
}
