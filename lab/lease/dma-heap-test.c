/* dma-heap-test —— 用 /dev/dma_heap/system 分配 dma-buf，imoprt 给 i915 做扫描缓冲 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/dma-heap.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

int main(int argc, char **argv) {
    int w = 2048, h = 1536;
    const char *dev = (argc > 1) ? argv[1] : "/dev/dri/card1";
    const char *heap = (argc > 2) ? argv[2] : "/dev/dma_heap/system";
    int stride = w * 4;
    size_t size = (size_t)stride * h;

    int hfd = open(heap, O_RDWR);
    if (hfd < 0) { perror("open heap"); return 1; }
    struct dma_heap_allocation_data data;
    memset(&data, 0, sizeof(data));
    data.len = size;
    data.fd_flags = O_RDWR | O_CLOEXEC;
    data.heap_flags = 0;
    int rc = ioctl(hfd, DMA_HEAP_IOCTL_ALLOC, &data);
    printf("heap alloc rc=%d fd=%u errno=%d\n", rc, data.fd, errno);
    if (rc) return 1;

    void *m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, (int)data.fd, 0);
    printf("mmap=%p errno=%d\n", m, errno);
    if (m != MAP_FAILED) memset(m, 0x33, size);

    int drm = open(dev, O_RDWR | O_CLOEXEC);
    if (drm < 0) { perror("open drm"); return 1; }
    uint32_t handle = 0;
    rc = drmPrimeFDToHandle(drm, (int)data.fd, &handle);
    printf("PrimeFDToHandle rc=%d handle=%u errno=%d\n", rc, handle, errno);
    if (rc) return 1;
    uint32_t hs[4] = {handle, 0, 0, 0}, ps[4] = {(uint32_t)stride, 0, 0, 0}, os[4] = {0};
    uint32_t fb = 0;
    rc = drmModeAddFB2(drm, w, h, 0x34325258, hs, ps, os, &fb, 0);
    printf("AddFB2 rc=%d fb=%u errno=%d\n", rc, fb, errno);
    printf(rc == 0 ? "SUCCESS: i915 可扫描 dma_heap 缓冲\n" : "FAIL\n");
    return 0;
}
