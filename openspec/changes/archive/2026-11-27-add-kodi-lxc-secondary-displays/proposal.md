# KoXide · Kodi 副屏的多后端桥接服务

**KoXide** 把同一台 PVE 上多个 LXC 的画面接到 Kodi 管理的副屏，由 Kodi 决定当前由哪个后端、哪个客户端占屏，并在后端之间协商切换。

## Why

家中 i9-13900H 的 PVE 运行多个 LXC。现有 PRELOAD 共享库接入 Kodi 的 GBM/DRM 初始化，为副屏占用另一组 HDMI 显示资源。Kodi 持有 DRM master，副屏通过 `drmModeCreateLease` 租给客户端，租约 fd 经共享目录的路径型 Unix socket 以 `SCM_RIGHTS` 跨容器传递。

2026-11-20 的真机实验回答了原设计提出的两个问题：

1. **跨 LXC 的 fd 能用**：lease fd 在接收端（无 /dev/dri 的容器）可以完成 `GetLease` 枚举、`CreateDumbBuffer`、`AddFB2`、`SetCrtc` 与 `PageFlip`；DMA-BUF 只能导入 **linear** 缓冲（i915 拒绝 compositor 的 tiled/compressed modifier，`AddFB2` 返回 EINVAL）。
2. **会话恢复因后端而异**：把副屏租给 Xorg（`-masterfd`）时，租约被收回后 Xorg 的 KMS 调用全部失败但不崩溃，客户端连接仍在——只是画面冻结，要重新上屏必须重启该 Xorg。Xvfb / Wayland 合成器作为常驻显示服务器时，租约丢失只影响“呈现进程”，会话与窗口全部保留。

## What Changes

1. **四种受支持的后端**，由 `/etc/koxide/panel.conf` 的 `backend` 键选择：
   - `xorg+lease`：客户端容器内启动器接收 lease fd，exec `Xorg -masterfd`，Xorg 的 modesetting 驱动**直接驱动副屏**。零拷贝、兼容任意 X 应用，但租约转移即丢失 X 会话；用于**不需要触控、不需要多 X server 切换**的场景。
   - `xvfb+pipe`：Xvfb 常驻，采集进程把画面写入共享 FIFO，Kodi 侧垫片读帧并翻页（旧管线，兼容与回退）。
   - `xvfb+dma`：Xvfb 常驻，客户端呈现进程持有 lease，把 Xvfb 画面写入扫描缓冲并直接翻页。
   - `wayland`：sway（wlroots，headless）常驻，用户自己的 Wayland 客户端渲染，呈现进程用 `zwlr_export_dmabuf` 拿到合成器输出的 dma-buf 并直接翻页。
2. **会话保持能力随后端声明**：`xorg+lease` 不能在租约转移后保留会话；另外三种可以。切换协议据此区分“普通切换”与“会丢失会话的切换”。
3. **协商切换**：会话保持型后端之间切换只转移 lease，**Xvfb 与 sway 都不重启**：`PAUSE` → 撤销租约 → `GRANT` → 首帧确认。与 `xorg+lease` 之间的切换按第 2 条区别处理。
4. **触摸**：宿主独占（`EVIOCGRAB`）触摸设备后按目标容器分流。X11 目标用 XTEST 注入；Wayland 目标用 `zwlr_virtual_pointer_v1` 注入，不依赖 libinput/session。
5. **Kodi 主屏隔离**：垫片隐藏副屏 connector/plane，Kodi 只看到主屏；副屏的 CRTC/plane 由垫片或租约持有者独占提交。

## Capabilities

### New Capabilities

- `lxc-display-backends` 规定四种后端的责任划分、会话保持能力、线性缓冲要求与帧生命周期。[后端规格](specs/lxc-display-backends/spec.md)
- `x11-session-recovery` 规定常驻显示服务器模型、租约丢失后的恢复等级与选路门槛。[恢复规格](specs/x11-session-recovery/spec.md)
- `secondary-output-control` 规定枚举、独占、协商消息与会话丢失型切换的边界。[控制规格](specs/secondary-output-control/spec.md)
- `client-provisioning` 规定 Kodi 侧与客户端容器各自的安装形态、自检与可操作指引。[接入规格](specs/client-provisioning/spec.md)

## Impact

- 宿主：Kodi 容器（200）加载垫片并出租副屏；面板容器（当前 212）运行 sway 或 Xvfb 与呈现进程；`xorg+lease` 模式下客户端容器自己跑 Xorg。
- 现有 profile / 客户端配置导入保持可用，多种模式共用同一块副屏与同一份配置。
- 旧的 `xvfb+pipe` 管线保留为回退；实测 CPU 约为 `wayland` 模式的 3 倍。

## 验证状态

真机验证记录见 [最终验证](ref/verification/2026-11-20-final.md)。前三种模式已端到端跑通（第四种 `xorg+lease` 另见 2026-11-20-route-a 记录）；`wayland` 为当前生产默认；`xorg+lease` 已验证可上屏（`xrandr` 2048x1536@59.99、实测 CPU ~6%），作为可选后端保留。