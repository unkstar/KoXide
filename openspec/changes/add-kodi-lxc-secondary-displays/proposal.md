# KoXide · Kodi 副屏的多后端桥接服务

**KoXide** 把同一台 PVE 上多个 LXC 的画面接到 Kodi 管理的副屏，由 Kodi 决定当前由哪个后端、哪个客户端占屏，并在后端之间协商切换而不重启任何显示服务器。

## Why

家中 i9-13900H 的 PVE 运行多个 LXC。现有 PRELOAD 共享库接入 Kodi 的 GBM/DRM 初始化，为副屏占用另一组 HDMI 显示资源。Kodi 持有 DRM master，副屏通过 `drmModeCreateLease` 租给客户端，租约 fd 经共享目录的路径型 Unix socket 以 `SCM_RIGHTS` 跨容器传递。

2026-11-20 的真机实验已经回答了原设计提出的两个问题：

1. **跨 LXC 的 fd 能用**：lease fd 在接收端（无 /dev/dri 的容器）可以完成 `GetLease` 枚举、`CreateDumbBuffer`、`AddFB2`、`SetCrtc` 与 `PageFlip`；DMA-BUF 只能导入 **linear** 缓冲（i915 拒绝 compositor 的 tiled/compressed modifier，`AddFB2` 返回 EINVAL）。
2. **会话恢复**：把副屏租给 Xorg（`-masterfd`）时，租约一被收回，Xorg 的 KMS 调用全部失败但不崩溃，客户端连接仍在——只是画面冻结；要重新上屏必须重启该 Xorg，X11 会话丢失。Xvfb / Wayland 合成器作为常驻显示服务器时，租约丢失只影响“呈现进程”，会话与窗口全部保留。

因此最终保留三种模式，全部基于同一套 lease 授权模型。

## What Changes

1. **三种受支持的后端**，由 `/etc/panel-backend` 选择：
   - `xvfb+pipe`：Xvfb 常驻，采集进程把画面写入共享 FIFO，Kodi 侧垫片读帧并翻页（旧管线，兼容与回退）。
   - `xvfb+dma`：Xvfb 常驻，客户端呈现进程持有 lease，把 Xvfb 画面写入扫描缓冲并直接翻页（B 路线）。
   - `wayland`：sway（wlroots，headless）常驻，Chromium 作为 Wayland 客户端渲染，呈现进程用 `zwlr_export_dmabuf` 拿到合成器输出的 dma-buf 并直接翻页。
2. **协商切换**：三种模式之间切换只转移“谁持有 lease”，**Xvfb 与 sway 都不重启**。切换由 Kodi 侧发起：`PAUSE`（当前持有者停帧、报告最后帧号）→ 撤销租约 → 授予下一个持有者 → 对方确认首帧。被撤销的一方保留进程与显示会话，只停止提交 KMS。
3. **触摸**：宿主独占（`EVIOCGRAB`）触摸设备后按目标容器分流。X11 目标用 XTEST 注入；Wayland 目标用 `zwlr_virtual_pointer_v1` 注入，不依赖 libinput/session。
4. **Kodi 主屏隔离**：垫片隐藏副屏 connector/plane，Kodi 只看到主屏；副屏的 CRTC/plane 由垫片或租约持有者独占提交。

## Capabilities

### New Capabilities

- `lxc-display-backends` 规定三种后端的责任划分、线性缓冲要求与帧生命周期。[后端规格](specs/lxc-display-backends/spec.md)
- `x11-session-recovery` 规定常驻显示服务器模型、租约丢失后的恢复等级与选路门槛。[恢复规格](specs/x11-session-recovery/spec.md)
- `secondary-output-control` 规定枚举、独占、协商消息与不重启切换的边界。[控制规格](specs/secondary-output-control/spec.md)

## Impact

- 宿主：Kodi 容器（200）加载垫片并出租副屏；面板容器（当前 212）运行 sway 或 Xvfb 与呈现进程；触摸设备由宿主独占并按目标分流。
- 现有 profile / 客户端配置导入保持可用，三种模式共用同一块副屏与同一份配置。
- 旧的 `xvfb+pipe` 管线保留为回退；实测 CPU 约为 `wayland` 模式的 3 倍。

## 验证状态

真机验证记录见 [最终验证](ref/verification/2026-11-20-final.md)。三种模式均已跑通；`wayland` 模式为当前生产默认。
