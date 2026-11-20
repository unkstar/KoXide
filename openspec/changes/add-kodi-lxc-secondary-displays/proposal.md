# KoXide · Kodi 副屏的 X Server 桥接服务

**KoXide** 把同一台 PVE 上多个 LXC 的 X11 桌面接到 Kodi 管理的副屏，由 Kodi 决定当前显示哪个容器的画面。

## Why

家中 i9-13900H 的 PVE 运行多个 LXC。现有 PRELOAD 共享库接入 Kodi 的 GBM/DRM 初始化，为副屏占用另一组 HDMI 显示资源。其他容器运行 Xvfb 和自有采集程序，将 X11 图像经 pipe 送回 Kodi，由 Kodi 填入缓冲并翻页。用户已观察到 pipe 比先前的 tmpfs 方案快。实际像素格式、拷贝次数、延迟及各容器使用的是独立 VF 还是同一 render node，均要在家中记录。

目标是让多个容器按需使用指定副屏，让负责显示的一方按该屏支持的模式和垂直同步节奏呈现，同时保留 Kodi 主屏。选路前要在真机回答两个问题。跨 LXC 取得的 fd 能完成哪些目标操作？把副屏交给另一个客户端再切回来时，原来的 X11 会话能否恢复？

## What Changes

1. 先在现有容器权限下，分别传递并实际使用副屏 DRM lease fd 和扫描输出缓冲的 DMA-BUF fd。两种结果独立记录。
2. 按 A → B → C 选择第一条同时通过显示和恢复验收的路线。A 让客户端 Xorg 的 `modesetting` 驱动以 `-masterfd <fd>` 接管物理副屏。B 在客户端使用 lease 对应的物理 DRM 设备分配缓冲、接入本地 Xvfb 并翻页。C 由 Kodi 分配缓冲并翻页，客户端向获得的 DMA-BUF 写入画面。
3. 在写产品协议前，对每条具备前置条件的路线做最小 X Server 生命周期实验。正常归还、强制抢占、显示器拔插、进程断连后，分别检查物理输出、原 X11 连接和原窗口。每轮切回原客户端，都要用可见的新帧证明它重新获得了副屏。
4. 功能与恢复验证后才产品化。PRELOAD 库读取主副屏配置，向授权客户端公布可用输出和显示模式，处理申请、拒绝、占用、归还、改派及显示拓扑变化。

## Capabilities

### New Capabilities

- `lxc-display-backends` 规定两种 fd 实验、三条呈现路径的顺序、责任及验证条件。[后端规格](specs/lxc-display-backends/spec.md)
- `x11-session-recovery` 规定有状态 X11 会话、翻页进度、失联后的恢复等级与选路门槛。[恢复规格](specs/x11-session-recovery/spec.md)
- `secondary-output-control` 规定配置、枚举、排他占用、协商消息及新旧授权的边界。[控制规格](specs/secondary-output-control/spec.md)

## Impact

家中需要定位现有 Kodi PRELOAD 初始化/析构、DRM 资源选择、采集程序、X Server 启动器和 pipe 翻页入口。实验只触碰配置指定的副屏。现有 pipe 继续作为对照与可用回退。可沿用当前硬解配置开展实验，物理 HDMI 由 Kodi 所在的 DRM 设备驱动。

## 给家中实施 agent

将压缩包解到家中项目根目录，保留 `openspec/changes/add-kodi-lxc-secondary-displays/` 层级。如果目标已有同名 change，先核对内容再合并。包内仅包含本次变更。先读[技术设计](design.md)，按[任务清单](tasks.md)推进。第一轮直接用[真机实验计划](ref/implementation_plans/2026-11-20-home-lab.md)和[X Server 恢复矩阵](ref/experiments/x11-recovery-matrix.md)。产品阶段的报文与时序在[控制协议](ref/design_notes/2026-11-20-control-protocol.md)。

当前交付为设计与实验规范。所有真机任务均待执行。可在家中项目根目录运行 `openspec validate add-kodi-lxc-secondary-displays --strict` 校验文档。
