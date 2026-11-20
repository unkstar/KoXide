# KoXide 显示路径、切换与恢复设计

## Context

Kodi 持有物理 DRM master，副屏通过 DRM lease 出租。租约 fd 可以 `SCM_RIGHTS` 跨 LXC 传递，接收方用自己收到的编号操作同一组内核对象。

2026-11-20 的真机实验确认了以下事实，后续设计以此为准：

1. 无 `/dev/dri` 的容器拿到 lease fd 后，可以 `drmModeGetLease` 枚举对象、`CreateDumbBuffer`、`AddFB2`、`SetCrtc`、`PageFlip`。
2. i915 接受 **linear** 系统内存 dma-buf 作为扫描缓冲（dma_heap 实测 `AddFB2 rc=0`）；**拒绝** 合成器 GBM 的 tiled/compressed modifier（`EINVAL`）。
3. 撤销 lease 后，持有者的 KMS 调用返回失败（如 `Configure crtc 0 failed`），但进程、X 连接、Wayland 客户端都不受影响——只是画面上不了屏。
4. 常驻显示服务器（Xvfb / sway）在租约切换后可以继续服务，只有“呈现进程”需要重建。

## Goals / Non-Goals

**Goals**：三种模式（`xvfb+pipe`、`xvfb+dma`、`wayland`）都能上屏；模式之间协商切换**不重启 Xvfb / sway**；切换后原会话（X 客户端、Wayland 客户端）保持。

**Non-Goals**：跨宿主机传输、替换 Kodi 的虚拟化驱动、把触摸做成独立的输入服务。

## Decisions

### 1. lease 是唯一的归属原语

Kodi 侧垫片是唯一的出租方：

- 启动时按 HDMI connector 动态识别副屏（不得写死 connector id），`drmSetMaster` 后 `SetCrtc` 占住副屏；
- 通过路径型 socket（`/opt/panel/lease.sock`，两容器共享）响应 `LEASE` / `REVOKE`；
- 用 `SO_PEERCRED` 取对端 pid：旧持有者进程还活着就回 `BUSY`，已消失才接管——避免两个客户端互相踢。
- 租约撤销后立即 `SetCrtc` 回自己的缓冲，保证撤租不会留下黑屏。

### 2. 三种后端与数据路径

| 模式 | 画面来源 | 谁提交 KMS | 每次更新成本 | 实测 CPU（2048x1536 仪表盘） |
| --- | --- | --- | --- | --- |
| `xvfb+pipe` | Xvfb | Kodi 垫片（读 FIFO 后翻页） | 抓帧 + 写 FIFO + 读 FIFO | ~17% |
| `xvfb+dma` | Xvfb | 客户端呈现进程 | 抓帧 + 拷入扫描缓冲 | ~17% |
| `wayland` | sway 合成器 | 客户端呈现进程 | 零拷贝（合成器直接扫描输出） | ~5% |

三种模式的显示服务器都常驻，切换只转移 lease 的持有者。

### 3. 线性缓冲是硬约束

- Wayland 合成器默认分配 tiled/CCS 缓冲，i915 拒绝扫描输出。启动合成器时设 `WLR_EGL_NO_MODIFIERS=1` 强制 linear。
- 需要“画进扫描缓冲”的呈现路径优先使用 **dma_heap**（`/dev/dma_heap/system`）或 lease fd 上的 dumb buffer。
- `udmabuf` 要求 memfd 已 seal（`F_SEAL_SHRINK|F_SEAL_GROW`）且需要 `CAP_SYS_RAWIO`，容器默认没有；不作为主路径。

### 4. 切换不重启显示服务器

切换流程（由 Kodi 侧发起，客户端配合）：

1. `PAUSE`：当前持有者停止提交新帧，报告最后帧号与 flush 结果；
2. 出租方 `drmModeRevokeLease`，收回 CRTC 并显示自己的占位画面；
3. `GRANT`：把新 lease 交给目标后端；
4. 目标后端确认首帧（`SetCrtc` 成功且完成一次翻页）后进入活动状态；
5. 被暂停一方保留进程与显示会话，等待下一次 `GRANT` 即可恢复。

要点：

- **显示服务器不重启**：Xvfb 与 sway 全程运行；切换只影响呈现进程与 KMS 提交权。
- 旧持有者的残留 fd 不参与新授权；新持有者必须用新 lease 重建 fb。
- 超时（建议 `PAUSE` 3 s、`GRANT` 10 s）到期即按失败处理并记录。

### 5. 帧生命周期

呈现进程必须使用**帧池**（≥2，推荐 3）：

- 收到新帧先取一个空闲槽；只有确认翻页完成后，才能回收被替换的槽；
- 立即销毁刚提交的帧会导致 `PageFlip` 返回 `ENOENT`（缓冲被合成器回收，fb 变成悬空引用）；
- Kodi 侧垫片的 FIFO 分支同样遵守“翻页成功才把旧槽交还生产者”。

### 6. 触摸分流

宿主独占触摸设备（`EVIOCGRAB`），按当前后端分流：

- X11 目标（`xvfb+*`）：`XTEST` 注入该 Xvfb；
- Wayland 目标：`zwlr_virtual_pointer_v1` 注入合成器，**不依赖 libinput/session**；
- Kodi 容器若直通了 `/dev/input`，用 `/dev/null` 覆盖绑定屏蔽该设备。

> 实验记录：容器里同时启用 libseat/seatd 时，headless 后端没有 DRM fd，渲染器会退化为无 dmabuf 状态（`Failed to get backend DRM FD`），导致 `export-dmabuf` 与扫描输出全部失效。因此 Wayland 模式**不使用 libinput**，输入走虚拟指针。

### 7. 失败与重启语义

- Kodi 重启会吊销全部租约：客户端检测 `lease.sock` 的 inode 变化或连接 EOF，退出并由 systemd 重新拉起，重新申请 lease；
- 呈现进程退出不影响显示服务器；重新拉起后先 `SetCrtc` 再翻页；
- 出租方退出后，客户端的 lease fd 失效，必须重新申请，不能复用旧 fd。

## 附：实验数据

详见 [最终验证](ref/verification/2026-11-20-final.md)。
