#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <linux/udmabuf.h>

static long try_udmabuf(int fd, size_t sz, const char *tag) {
    struct udmabuf_create req;
    memset(&req, 0, sizeof(req));
    req.memfd = (uint32_t)fd;
    req.offset = 0;
    req.size = sz;
    errno = 0;
    long r = ioctl(open("/dev/udmabuf", O_RDWR), UDMABUF_CREATE, &req);
    printf("%s: fd=%ld errno=%d (%s)\n", tag, r, errno, strerror(errno));
    return r;
}

int main(void) {
    size_t sz = 12582912;
    /* 1) /dev/shm 普通文件（Xvfb -fbdir 产出的就是这种） */
    const char *path = "/dev/shm/xvfb-fb-test";
    int f = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (f < 0) { perror("open shm file"); return 1; }
    if (ftruncate(f, (off_t)sz)) { perror("ftruncate"); }
    unsigned char *m = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
    if (m == MAP_FAILED) { perror("mmap"); return 1; }
    memset(m, 0x5a, sz);
    try_udmabuf(f, sz, "tmpfs file");

    /* 2) 带 sealing 的 memfd */
    int mfd = memfd_create("sealed", MFD_ALLOW_SEALING | MFD_CLOEXEC);
    ftruncate(mfd, (off_t)sz);
    void *mm = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
    memset(mm, 0x11, sz);
    fcntl(mfd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW);
    try_udmabuf(mfd, sz, "sealed memfd");
    unlink(path);
    return 0;
}
