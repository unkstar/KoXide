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

int main(void) {
    printf("UDMABUF_CREATE=0x%lx sizeof(struct)=%zu\n",
           (unsigned long)UDMABUF_CREATE, sizeof(struct udmabuf_create));
    int ufd = open("/dev/udmabuf", O_RDWR);
    if (ufd < 0) { perror("open"); return 1; }
    size_t sizes[] = {4096, 65536, 1048576, 12582912};
    for (int i = 0; i < 4; i++) {
        size_t sz = sizes[i];
        int memfd = memfd_create("t", 0);
        if (memfd < 0) { perror("memfd"); continue; }
        if (ftruncate(memfd, (off_t)sz)) { perror("ftruncate"); }
        unsigned char *m = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0);
        memset(m, 0x5a, sz);
        struct udmabuf_create req;
        memset(&req, 0, sizeof(req));
        req.memfd = (uint32_t)memfd;
        req.offset = 0;
        req.size = sz;
        errno = 0;
        long r = ioctl(ufd, UDMABUF_CREATE, &req);
        printf("size=%zu -> fd=%ld errno=%d (%s)\n", sz, r, errno, strerror(errno));
        if (r >= 0) close((int)r);
        munmap(m, sz);
        close(memfd);
    }
    return 0;
}
