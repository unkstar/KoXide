# KoXide 实施任务

状态以真机实验结果为准（2026-11-20/24，家中 PVE）。证据见 [最终验证](ref/verification/2026-11-20-final.md)。

## 1. 现状与跨容器 fd ✅

- [x] 1.1 定位 PRELOAD 垫片、租约、翻页、采集与启动入口，记录硬件/PVE/驱动/LXC 设备映射与 pipe 基线。
- [x] 1.2 路径型 Unix socket + `SCM_RIGHTS`：memfd 跨 LXC 传递（200 → 211，fd 3 → fd 4，内容读回一致）。
- [x] 1.3 lease fd 的接收、枚举（connector/crtc/plane 三对象）、实际翻页与撤销，主屏不受影响。
- [x] 1.4 DMA-BUF：dma_heap 缓冲可被 i915 扫描输出（`AddFB2 rc=0`）；合成器 tiled modifier 被拒（EINVAL），需线性。

## 2. 路线实验 ✅

- [x] 2.1 X11 哨兵与帧号观测：确认“PID 存活 ≠ 画面在走”，以实际扫描输出判定。
- [x] 2.2 路线 A（客户端 Xorg `-masterfd`）：`:99` 正常、`xrandr` 报 2048x1536@59.99、可上屏、CPU ~6%；**收回租约后必须重启 Xorg，X11 会话丢失**。
- [x] 2.3 路线 B（Xvfb 常驻 + 呈现进程）：`SetCrtc`/翻页可用；全帧直拷与 pipe 持平（~17%）。
- [x] 2.4 路线 C（Kodi 分配 DMA-BUF）：未作为主路径，dma_heap 已验证可替代。
- [x] 2.5 恢复矩阵：A 丢失会话；B/Wayland 仅需重建呈现进程。
- [x] 2.6 选路：四种后端并存（`xorg+lease`、`xvfb+pipe`、`xvfb+dma`、`wayland`），按场景选择。

## 3. 产品化（进行中）

- [x] 3.1 垫片按 HDMI 类型动态识别副屏；`/etc/koxide/panel.conf` 的 `backend` 选择后端；Kodi 主屏隔离。
- [x] 3.2 单租约 + `SO_PEERCRED` 存活判定（`BUSY` / 接管），避免多客户端互踢。
- [x] 3.3 Wayland 后端：sway headless + `export-dmabuf` + 线性缓冲（`WLR_EGL_NO_MODIFIERS=1`），实测零拷贝约 5% CPU。
- [x] 3.4 触摸：宿主 `EVIOCGRAB` + 按目标分流（X11 用 XTEST，Wayland 用 `zwlr_virtual_pointer`）。
- [x] 3.5 租约失效自愈：客户端在 KMS 失败后尝试重新申请租约，成功即重建 `SetCrtc`；拔插后自动恢复出图。
- [x] 3.6 面板模式按帧尺寸匹配（`pick_mode`），不再固定 `modes[0]`。
- [x] 3.7 协商切换：实现 `PAUSE` / `REVOKE` / `GRANT` / `RESUME`，验证会话保持型后端互切且 Xvfb/sway 不重启。
- [x] 3.8 会话丢失型切换：`xorg+lease` 与其他后端之间的切换确认流程与 Xorg 重建。
- [ ] 3.9 切换期间的主屏回归、触摸不中断、超时与失败回退的自动化用例。
- [ ] 3.10 端到端延迟测量（触摸 → 画面）与各后端性能基线纳入验收。
- [x] 3.11 切源角标：`OSD_SHOW` 与各后端（X11 覆盖窗口 / layer-shell）实现，默认 3 s。
- [x] 3.12 待机画面：垫片绘制 PM5544 测试卡，无可用源时自动进入。
- [x] 3.13 面板分辨率：`PANEL_INFO` 与 `panel.conf`（`panel_mode`/`hdmi_connector`），各后端按目标尺寸配置显示服务器。
- [x] 3.14 Kodi 侧交付：`libkoxide-panel.so` + `panel.conf` + `koxide-ctl`。
- [x] 3.15 客户端交付：`koxide-agent`（serve/doctor/status）+ `agent.conf` + systemd 单元。
- [x] 3.16 `koxide-install-client` 与 `koxide-lxc-setup`：幂等安装、LXC 绑定修改可回滚、自动 doctor。
- [x] 3.17 `docs/koxide-client-setup.md`：四种后端的分步指引与常见故障。
- [x] 3.18 `koxide-setup` 交互式配置：点亮编号确认主副屏、分辨率与帧率选择、写 `panel.conf`。
- [ ] 3.19 交付与升级：tar.gz + install.sh、stop→replace→start、`--graceful` 归还租约。
- [x] 3.20 日志与观测：`/var/log/koxide/*`、logrotate、`koxide-ctl status` 字段。
- [x] 3.21 安全：socket `0660` + `koxide` 组、触摸注入来源校验。（实测：`srw-rw---- root koxide /opt/panel/lease.sock`，组 `koxide` gid1000 存在；`kx-xinject` 允许列表默认 `127.0.0.1,192.168.2.10`，越权来源被拒）
- [x] 3.22 行为边界：单屏不出租、无配置不接管、hook 未命中不提供租约。（代码与日志双重确认：`no config … not taking over`、`shim disabled by /run/koxide/disabled`、`single display (%d), not offering lease service`）
## 执行记录（2026-11-26）

- 性能基线已实测并写入 `docs/koxide-client-setup.md`「性能实测」一节：pipe 57–60 fps、dma 58 fps、xorg 无抓帧路径（无法用帧计数器量化）。
- 3.10 的**性能基线**部分已具备数据；**触摸→画面端到端延迟**仍未测量，故保留未勾选。
- 3.9 的自动化用例未建立；本轮只做了人工切换验证（含 `wayland ↔ xvfb-pipe`、`wayland ↔ xorg-lease` 双向）。
- 3.21 / 3.22 未在本轮复核，保持未勾选。
- xorg 帧率无法量化：Xorg 无帧率工具，租约路径上 `drm_vblank_event` tracepoint 计数为 0；已验证其可见刷新上界为面板 60Hz，写入文档。
- 重启验证完成：211 重启后仅 `panel-xvfb/kiosk-x/touch-x/x-pipe` 自启，`x-dma`、`xorg-present` 保持 inactive，单元参数（`--fps 60 --fbdir`）保留；对应 P1-5/P1-6 已闭环。

- [x] 3.22b 垫片热插拔巡检（面板出现/消失/换屏，不重启 Kodi）与动态隐藏过滤。
- [x] 3.22a `koxide-check`：Kodi 启动前检查主屏，缺失时在所有屏显示提示并暂停启动。