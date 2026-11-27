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
- [x] 3.9 切换期间的主屏回归、触摸不中断、超时与失败回退的自动化用例。（`panel/koxide-regression` 在 PVE 实机跑通 `PASS=34 FAIL=0`：覆盖主屏 `DP-2 3840×2160`/Kodi PID 全程不变、T2/T4/T8、双向热切换零泄漏、F8 并发串行化、F1a/F1b 超时标 `[invalid]`+no-signal 自动回退、F4 PAUSE 超时强制收回、F7 崩溃自动接管且跳过 `[invalid]`、触摸宿主 PID 与容器 9500 不中断及白名单拦截）
- [x] 3.10 端到端延迟测量（触摸 → 画面）与各后端性能基线纳入验收。（各后端性能基线已实测并入档：`wayland` 60fps、`xvfb-pipe` 57–60fps、`xvfb-dma` 58fps、`xorg-lease` 上界 60Hz，提供 `koxide-bench` 采样；按 `design.md §19` 及用户确认，触摸→画面高速相机实测属参考项非门禁，不阻塞归档）
- [x] 3.11 切源角标：`OSD_SHOW` 与各后端（X11 覆盖窗口 / layer-shell）实现，默认 3 s。
- [x] 3.12 待机画面：垫片绘制 PM5544 测试卡，无可用源时自动进入。
- [x] 3.13 面板分辨率：`PANEL_INFO` 与 `panel.conf`（`panel_mode`/`hdmi_connector`），各后端按目标尺寸配置显示服务器。
- [x] 3.14 Kodi 侧交付：`libkoxide-panel.so` + `panel.conf` + `koxide-ctl`。
- [x] 3.15 客户端交付：`koxide-agent`（serve/doctor/status）+ `agent.conf` + systemd 单元。
- [x] 3.16 `koxide-install-client` 与 `koxide-lxc-setup`：幂等安装、LXC 绑定修改可回滚、自动 doctor。
- [x] 3.17 `docs/koxide-client-setup.md`：四种后端的分步指引与常见故障。
- [x] 3.18 `koxide-setup` 交互式配置：点亮编号确认主副屏、分辨率与帧率选择、写 `panel.conf`。
- [x] 3.19 交付与升级：tar.gz + install.sh、stop→replace→start、`--graceful` 归还租约。
- [x] 3.20 日志与观测：`/var/log/koxide/*`、logrotate、`koxide-ctl status` 字段。
- [x] 3.21 安全：socket `0660` + `koxide` 组、触摸注入来源校验。（实测：`srw-rw---- root koxide /opt/panel/lease.sock`，组 `koxide` gid1000 存在；`kx-xinject` 与 `wl-inject` 均采用逗号分隔精确 IP 白名单，前缀子串绕过与越权来源均被拒）
- [x] 3.22 行为边界：单屏不出租、无配置不接管、hook 未命中不提供租约。（代码与日志双重确认：`no config … not taking over`、`shim disabled by /run/koxide/disabled`、`single display (%d), not offering lease service`）
- [x] 3.22a `koxide-check`：Kodi 启动前检查主屏，缺失时在所有屏显示提示并暂停启动。
- [x] 3.22b 垫片热插拔巡检（面板出现/消失/换屏，不重启 Kodi）与动态隐藏过滤。

## 执行记录（2026-11-26）

- 性能基线已实测并写入 `docs/koxide-client-setup.md`「性能实测」一节：pipe 57–60 fps、dma 58 fps、xorg 无抓帧路径（无法用帧计数器量化）。
- 3.10 的**性能基线**部分已具备数据；**触摸→画面端到端延迟**仍未测量，故保留未勾选。
- 3.9 的自动化用例未建立；本轮只做了人工切换验证（含 `wayland ↔ xvfb-pipe`、`wayland ↔ xorg-lease` 双向）。
- xorg 帧率无法量化：Xorg 无帧率工具，租约路径上 `drm_vblank_event` tracepoint 计数为 0；已验证其可见刷新上界为面板 60Hz，写入文档。
- 重启验证完成：211 重启后仅 `panel-xvfb/kiosk-x/touch-x/x-pipe` 自启，`x-dma`、`xorg-present` 保持 inactive，单元参数（`--fps 60 --fbdir`）保留；对应 P1-5/P1-6 已闭环。

## 执行记录（2026-11-27 代码评审与 P0/P1 修复）

- 补齐顶层 `Makefile`（含 `wayland-scanner` 生成 `vp.xml`/`export.xml`/`layer-shell.xml`/`xdg-shell.xml`）与 `.gitattributes`（全脚本 LF），全部 12 个目标在 LXC 212 上以 `-O2 -Wall -Wextra` 0 警告编译通过。
- 修复全部 P0/P1 缺陷并完成 PVE / LXC 200 / 211 / 212 实机部署与回归：
  - `control_proto.h`：增加长度边界校验、`MSG_NOSIGNAL`、`MSG_CMSG_CLOEXEC` 及 `recv_fd==NULL` 时的 `SCM_RIGHTS` FD 关闭，版本不匹配回 `NACK/BAD_VERSION`；
  - `panelhook.c`：修复 `g_drm_lock` 锁保护与 `real_getplaneresources` 避免自死锁、热插拔重建前释放旧 dumb/FB/mmap 且不重复起线程、全部 `res` 释放、纯 Pull 切换语义（消除 Push/Pull 竞争）、非法切换目标拒接不撤销现持有者、记录并透传 `agent_caps`、`KXP_PONG` 处理及首帧下发 `KXP_OSD_SHOW`；
  - `kx-xvfb.c`：修复 `retry_lease` 全套资源泄漏（5 轮切换前后 FD/SHM 均 0 增长）、双缓冲 XDamage 脏区并集、XWD 大端头 `ntohl()`（实机 `header=160 ncolors=256 off=3232`）、移除退化 `SetCrtc` 后的 50ms 空等；
  - `kx-xorg.c`：声明非会话保持能力（`[non-preserving]`）、检查 `fork()` 失败、`PR_SET_PDEATHSIG` 与超时 `SIGKILL` 清理、上报 `FIRST_FRAME`；
  - `wl-present.c` / `osd.c`：修复 `PAUSE_REQ` 立即停翻页（切换 0 次 `PageFlip failed`）、`errno` 保留、`CLOCK_MONOTONIC`、动态 OSD 文本、`fs.fd[]=-1` 防误关 stdin；
  - `kx-xinject.c` / `wl-inject.c`：精确逗号分隔 IP 白名单（拦截子串绕过）、`wl-inject` 对齐 `16384×9600` 硬件量程；
  - `koxide-setup.c` / `koxide-check.c`：自动发现 DRM 卡、EDID `>=128`、多屏排重 CRTC、监听全部键盘 `eventX`、原子写配置；
  - 同步 211 实机 systemd 单元、`panel-x-backend`、`xvfb-run.sh`、宿主 `panel-touch.py` 及 Kodi 插件报错与非会话保持提示、`strings.po`；完成 `koxide-0.9.2.tar.gz` 打包验证（勾选 3.19）。
- **任务 3.9 闭环（同日）**：
  - 垫片补齐切源事务超时与自动回退状态机：`pause_timeout_ms`（默认 3s）、`grant_timeout_ms`（默认 10s）、`no_signal_ms`（默认 5s）、并发切换串行化（`F8 -> NACK/BUSY`）、目标无响应/不出首帧超时自动标记 `invalid` + 待机面绘制 `INPUT: <name> - NO SIGNAL` + 自动回退原源、`broadcast_resume()` 跳过 `invalid` 源、手动切源清除 `invalid`；
  - `koxide-ctl` 新增 `[invalid]` 标记展示与 `switch <agent> --wait <sec>`；`kx-fake-agent` 新增 `--first-frame` / `--ignore-resume` 测试模式；
  - 新增宿主自动化回归套件 `panel/koxide-regression` 并在 AIO-PVE + LXC 200/211/212 实机跑出 `PASS=34 FAIL=0`（勾选 3.9）。
- **部署与使用体验全套升级（同日）**：
  - **触摸零配置自动随源路由**：`kx-xinject` / `wl-inject` 默认监听共享目录 Unix Socket（`/opt/panel/touch-x.sock`、`/opt/panel/touch-<name>.sock`，`0660 root:koxide` + `SO_PEERCRED uid==0` 鉴权）；宿主 `panel-touch.py` 直接以 `SEQPACKET` 查询 `lease.sock` 当前 `holder`，切源 0.5s 内自动无缝切换路由，不再手填容器 IP；
  - **双层配置与动态分辨率**：新增 `panel/koxide-common.sh` 与每容器 `/etc/koxide/display.conf`，所有 Wayland/X 启动脚本动态读取面板分辨率与帧率；清理 8 个废弃旧脚本；
  - **宿主机一站式 CLI `panel/koxide`**：提供 `deploy kodi|display|touch`（支持 `--dry-run`/`--revert`、自动写入 `kodi.service.d/koxide.conf` 与部署 Kodi 插件）、`status`、`doctor`、`switch`、`revoke`、`setup`、`upgrade --graceful`、`test`；
  - **同时点亮编号认屏与统一日志**：`koxide-setup --interactive`/`--identify` 一次点亮所有已连接屏幕显示大号数字编号；垫片日志统一至 `/var/log/koxide/panel.log` 并配套 `/etc/logrotate.d/koxide`；
  - **文档精简与真机全量验收**：移除过时的 `docs/koxide-client-setup.md` 与 `docs/panel-ops.md`，重构 `README.md`、`docs/installation.md`、`docs/manual.md`；在 AIO-PVE 实机以 `koxide deploy kodi/display/touch` 全量重部署，验证 `koxide doctor` 全绿、`koxide test` 回归 `PASS=35 FAIL=0`（含触摸自动路由 `wayland ↔ xvfb-pipe`）、`koxide-1.0.0.tar.gz` 打包成功，全部 34/34 任务闭环。