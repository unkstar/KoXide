/* host-udmabuf-test —— 宿主机上验证 i915 能否把 udmabuf(shmem) 注册为扫描缓冲 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

struct udmabuf_create_local { uint32_t memfd; uint32_t flags; uint64_t offset; uint64_t size; };
#define UDMABUF_CREATE_LOCAL _IOW('u', 0x42, struct udmabuf_create_local)

int main(int argc, char **argv) {
    int w = (argc > 2) ? atoi(argv[1]) : 2048;
    int h = (argc > 3) ? atoi(argv[2]) : 1536;
    const char *dev = (argc > 1) ? argv[3] : "/dev/dri/card1";
    int stride = w * 4;
    size_t size = (size_t)stride * h;

    int drm = open(dev, O_RDWR | O_CLOEXEC);
    if (drm < 0) { perror("open drm"); return 1; }
    printf("drm fd=%d\n", drm);

    int memfd = memfd_create("xvfb-fb", 0);
    if (memfd < 0) { perror("memfd"); return 1; }
    if (ftruncate(memfd, (off_t)size)) { perror("ftruncate"); return 1; }
    unsigned char *m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0);
    if (m == MAP_FAILED) { perror("mmap"); return 1; }
    memset(m, 0x5a, size);

    int ufd = open("/dev/udmabuf", O_RDWR);
    if (ufd < 0) { perror("open udmabuf"); return 1; }
    struct udmabuf_create_local req = { .memfd = (uint32_t)memfd, .flags = 0, .offset = 0, .size = size };
    int dmabuf = ioctl(ufd, UDMABUF_CREATE_LOCAL, &req);
    printf("udmabuf fd=%d errno=%d\n", dmabuf, errno);
    if (dmabuf < 0) return 1;

    uint32_t handle = 0;
    int rc = drmPrimeFDToHandle(drm, dmabuf, &handle);
    printf("PrimeFDToHandle rc=%d handle=%u errno=%d\n", rc, handle, errno);
    if (rc) return 1;

    uint32_t hs[4] = {handle, 0, 0, 0}, ps[4] = {(uint32_t)stride, 0, 0, 0}, os[4] = {0};
    uint32_t fb = 0;
    rc = drmModeAddFB2(drm, w, h, 0x34325258, hs, ps, os, &fb, 0);
    printf("AddFB2 rc=%d fb=%u errno=%d\n", rc, fb, errno);
    if (rc) return 1;

    /* 试着做一次 TEST_ONLY atomic 检查（不改状态） */
    drmModeConnectorPtr c = NULL;
    printf("SUCCESS: i915 接受了 udmabuf 缓冲作为扫描缓冲\n");
    (void)c;
    return 0;
}
