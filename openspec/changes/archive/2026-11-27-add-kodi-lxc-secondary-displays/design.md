# KoXide 显示路径、切换与恢复设计

## Context

Kodi 持有物理 DRM master，副屏通过 DRM lease 出租。租约 fd 可以 `SCM_RIGHTS` 跨 LXC 传递，接收方用自己收到的编号操作同一组内核对象。

2026-11-20 的真机实验确认了以下事实：

1. 无 `/dev/dri` 的容器拿到 lease fd 后，可以 `drmModeGetLease` 枚举对象、`CreateDumbBuffer`、`AddFB2`、`SetCrtc`、`PageFlip`。
2. i915 接受 **linear** 系统内存 dma-buf 作为扫描缓冲（dma_heap 实测 `AddFB2 rc=0`）；**拒绝** 合成器 GBM 的 tiled/compressed modifier（`EINVAL`）。
3. 撤销 lease 后，持有者的 KMS 调用返回失败（如 `Configure crtc 0 failed`），但进程、X 连接、Wayland 客户端都不受影响——只是画面上不了屏。
4. 常驻显示服务器（Xvfb / sway）在租约切换后可以继续服务，只有“呈现进程”需要重建；**Xorg 直接用 lease 时不满足这一条**，它本身就是显示服务器，租约一换就必须重启。

## Goals / Non-Goals

**Goals**：四种模式（`xorg+lease`、`xvfb+pipe`、`xvfb+dma`、`wayland`）都能上屏；会话保持型后端之间协商切换**不重启 Xvfb / sway**；切换后原会话（X 客户端、Wayland 客户端）保持；会话丢失型后端（`xorg+lease`）的行为在协议里显式声明。

**Non-Goals**：跨宿主机传输、替换 Kodi 的虚拟化驱动、把触摸做成独立的输入服务。

## Decisions

### 1. lease 是唯一的归属原语

Kodi 侧垫片是唯一的出租方：

- 启动时按 HDMI connector 动态识别副屏（不得写死 connector id），`drmSetMaster` 后 `SetCrtc` 占住副屏；
- 通过路径型 socket（`/opt/panel/lease.sock`，两容器共享）响应 `LEASE` / `REVOKE`；
- 用 `SO_PEERCRED` 取对端 pid：旧持有者进程还活着就回 `BUSY`，已消失才接管——避免两个客户端互相踢；
- 租约撤销后立即 `SetCrtc` 回自己的缓冲，保证撤租不会留下黑屏。

### 2. 四种后端与数据路径

| 模式 | 画面来源 | 谁提交 KMS | 每次更新成本 | 会话保持 | 实测 CPU（2048x1536 仪表盘） |
| --- | --- | --- | --- | --- | --- |
| `xorg+lease` | 客户端 Xorg 自己渲染 | 客户端 Xorg | 0 拷贝 | ❌ 租约转移后必须重启 Xorg | ~6% |
| `xvfb+pipe` | Xvfb | Kodi 垫片（读 FIFO 后翻页） | 抓帧 + 写 FIFO + 读 FIFO | ✅ | ~17% |
| `xvfb+dma` | Xvfb | 客户端呈现进程 | 抓帧 + 拷入扫描缓冲 | ✅ | ~17% |
| `wayland` | sway 合成器 | 客户端呈现进程 | 零拷贝（合成器直接扫描输出） | ✅ | ~5% |

### 3. `xorg+lease` 的适用与代价

- 启动器接收 lease fd，清 `FD_CLOEXEC` 后 exec `Xorg :N -masterfd <fd>`；Xorg 的 modesetting 驱动直接驱动副屏，不存在抓帧/拷贝环节。
- 适用条件：**不需要触控**、**不需要在多个 X server 之间切换**、希望最大化兼容性（任意 X 应用，包括需要 DRI3/Present 的场景）。
- 代价：租约一旦被撤销或转移，Xorg 无法重新获得该 CRTC，必须重启 Xorg——X 会话丢失。因此它是**会话丢失型**后端。
- 出租方在授予/撤销租约时必须把该后端的 `session_preserving=false` 告知控制端；控制端在切换走之前必须显式确认（见控制规格）。

### 4. 线性缓冲是硬约束

- Wayland 合成器默认分配 tiled/CCS 缓冲，i915 拒绝扫描输出。启动合成器时设 `WLR_EGL_NO_MODIFIERS=1` 强制 linear。
- 需要“画进扫描缓冲”的呈现路径优先使用 **dma_heap**（`/dev/dma_heap/system`）或 lease fd 上的 dumb buffer。
- `udmabuf` 要求 memfd 已 seal（`F_SEAL_SHRINK|F_SEAL_GROW`）且需要 `CAP_SYS_RAWIO`，容器默认没有；不作为主路径。

### 5. 切换不重启显示服务器（会话保持型后端之间）

1. `PAUSE`：当前持有者停止提交新帧，报告最后帧号与 flush 结果；
2. 出租方 `drmModeRevokeLease`，收回 CRTC 并显示自己的占位画面；
3. `GRANT`：把新 lease 交给目标后端；
4. 目标后端确认首帧（`SetCrtc` 成功且完成一次翻页）后进入活动状态；
5. 被暂停一方保留进程与显示会话，等待下一次 `GRANT` 即可恢复。

要点：

- **显示服务器不重启**：Xvfb 与 sway 全程运行；切换只影响呈现进程与 KMS 提交权。
- 旧持有者的残留 fd 不参与新授权；新持有者必须用新 lease 重建 fb。
- 超时（建议 `PAUSE` 3 s、`GRANT` 10 s）到期即按失败处理并记录。

### 6. 与 `xorg+lease` 的切换

- **切到 A**：出租方把 lease 授给 A 的启动器，后者 exec 新 Xorg；A 的上屏确认 = 新 Xorg 完成首次 modeset。
- **从 A 切走**：撤销 lease 后 A 的 Xorg 画面冻结且无法恢复，控制端必须：(a) 明确告知“该 X 会话将终止”，(b) 由 A 侧进程退出并让服务管理器重建，或等下次 `GRANT` 时重建 Xorg。
- 协议层用 `session_preserving` 标志区分，不把 A 当作可热切换后端。

### 7. 帧生命周期

呈现进程必须使用**帧池**（≥2，推荐 3）：

- 收到新帧先取一个空闲槽；只有确认翻页完成后，才能回收被替换的槽；
- 立即销毁刚提交的帧会导致 `PageFlip` 返回 `ENOENT`（缓冲被合成器回收，fb 变成悬空引用）；
- Kodi 侧垫片的 FIFO 分支同样遵守“翻页成功才把旧槽交还生产者”。

### 8. 触摸分流

宿主独占触摸设备（`EVIOCGRAB`），按当前后端分流：

- X11 目标（`xvfb+*`、需要时也可用于 `xorg+lease`）：`XTEST` 注入对应 X server；
- Wayland 目标：`zwlr_virtual_pointer_v1` 注入合成器，**不依赖 libinput/session**；
- Kodi 容器若直通了 `/dev/input`，用 `/dev/null` 覆盖绑定屏蔽该设备。

> 实验记录：容器里同时启用 libseat/seatd 时，headless 后端没有 DRM fd，渲染器会退化为无 dmabuf 状态（`Failed to get backend DRM FD`），导致 `export-dmabuf` 与扫描输出全部失效。因此 Wayland 模式**不使用 libinput**，输入走虚拟指针。

### 9. 失败与重启语义

- Kodi 重启会吊销全部租约：客户端检测 `lease.sock` 的 inode 变化或连接 EOF，退出并由 systemd 重新拉起，重新申请 lease；
- 呈现进程退出不影响显示服务器；重新拉起后先 `SetCrtc` 再翻页；
- 出租方退出后，客户端的 lease fd 失效，必须重新申请，不能复用旧 fd；
- 租约失效判据：优先“尝试申请新租约”——拿到即说明旧租约已失效；返回 `BUSY` 说明租约仍归自己（仅 CRTC 暂时无效，如拔屏）。`drmModeGetLease` 在撤销后仍可能成功，不能作为判据。

### 10. 自动切换与待机画面

- 出租方维护按配置排序的**源列表**；当前源消失（进程退出、首帧超时、租约释放）时自动尝试下一个可用源。
- **失败即失效**：某个源切换失败后标记为 invalid，不再参与自动切换，直到有人手动再次选择它（没有基于时间的冷却）。
- 无可用源时进入 **STANDBY**：由**垫片自己**绘制老式电视台测试卡（Philips PM5544 式：彩条 + 中央圆 + 网格 + 台标），因为垫片是 DRM master，任何客户端都不在时它仍能出图并翻页。
- 待机画面必须同时覆盖“主屏不受影响”：只在副屏 CRTC 上绘制。
- 面板拔掉时待机自然黑屏（无连接器）；面板回来自动重进待机或恢复源。

### 11. 控制协议

- 采用**带版本号的二进制帧**（16 字节头 + 定长/变长 payload），不使用 JSON：字段小端、`req_id` 回填、`lease_seq` 单调递增。
- 版本不匹配回 `NACK/BAD_VERSION` 并断开；未知消息类型回 `NACK/UNKNOWN_TYPE`，不崩溃。
- 状态机、消息表、失败矩阵见 [控制协议](ref/design_notes/control-protocol.md)。
- 切换串行化：同一时刻只允许一个进行中的切换，其余请求回 `BUSY`。
- 超时定稿：`PAUSE` 3 s、`GRANT`（首帧）10 s，均可配置。

### 12. 切源角标（OSD）

- 切到新源后，在**右上角**显示英文角标 `Input: <name>`，默认 3 s 后淡出（TV 式交互）；i18n 留待以后。
- X11 后端画一个覆盖窗口；Wayland 后端画 `layer-shell` 顶部右侧 surface。
- 待机时由垫片在 PM5544 上绘制 `Input: Standby`。
- 后端未实现 OSD 时降级为"垫片在交权前把角标画进占位帧"。

### 13. 租约竞争：先到先得

- 不排队：第二个申请者立即 `NACK/BUSY`，自行指数退避重试。
- 持有者释放或消失后，正在重试的申请者自然拿到。

### 14. 面板分辨率：识别与配置

- **识别**：`PANEL_INFO` 返回连接器模式表（EDID 顺序，首项为首选）；面板重插后重新读取；授予租约时带 `mode_index`。
- **配置**：`/etc/koxide/panel.conf` 的 `panel_mode`（`auto` 或面板报告支持的任意 `WxH`）、`hdmi_connector`（`auto` 或指定）、`osd_ms`、`osd_text`。
- **默认**：不配置时用面板报告的最佳（首选）分辨率；显式配置可强制到面板支持的其他模式，满足特殊需求。
- **对齐**：各后端把自己的显示服务器配到目标尺寸（sway output mode / Xvfb -screen / xrandr）。
- **兜底**：呈现进程仍按帧尺寸匹配模式（`pick_mode`）；找不到回 `NACK/MODE_UNSUPPORTED`。
- **不缩放**：呈现路径不做缩放，尺寸不一致按配置错误处理并回退待机。
- **非目标**：KoXide 不管理显示服务器内的窗口。分辨率变化后应用是否仍全屏，由客户端的 kiosk 模式、窗口管理器规则或应用自身处理；文档里只给建议，不做要求。

### 15. 产品形态

**Kodi 侧（最小集）**

| 交付物 | 作用 |
| --- | --- |
| `libkoxide-panel.so` | PRELOAD 垫片：租约、源列表、自动切换、OSD、待机、控制 socket |
| `/etc/koxide/panel.conf` | `panel_mode`、`hdmi_connector`、`osd_ms`、超时、源列表顺序 |
| Kodi 启动环境变量 | `LD_PRELOAD=/usr/local/lib/libkoxide-panel.so`、`KOXIDE_CONF=/etc/koxide/panel.conf` |
| `koxide-ctl` | `status` / `list` / `switch <backend>` / `standby` |

**客户端容器侧**

| 交付物 | 作用 |
| --- | --- |
| `koxide-agent`（单二进制，含四种后端） | `serve --backend wayland\|xvfb+pipe\|xvfb+dma\|xorg+lease`、`doctor`、`status`；`agent.conf` 里的 `panel_id` 声明它服务哪块副屏 |
| `/etc/koxide/agent.conf` | 后端、`panel_mode`、socket 路径、渲染参数、是否声明触摸 |
| `koxide-agent.service` | `Restart=always`、`RestartSec=2`，退避由 agent 内部处理 |
| `koxide-install-client` | 幂等安装：复制二进制/配置/服务、写 LXC 绑定与 cgroup 规则、enable、自动跑 `doctor` |

> 后端不拆成多个二进制：部署面只有一个文件、一个 unit、一份配置；后端差异由 `--backend` 选择，公共部分（socket、租约、帧池、恢复）只实现一次。

**宿主侧辅助**

`koxide-lxc-setup <ctid> --backend <...>`：修改 `/etc/pve/lxc/<id>.conf` 的绑定与设备规则（`/opt/panel`、`/dev/dri/renderD128`、`/dev/input/event*`、`/run/udev`），提示重启容器。

**`doctor` 自检项**

1. `/opt/panel/lease.sock` 存在且可连接；
2. `HELLO` 版本匹配；
3. `PANEL_INFO` 有模式表且目标模式存在；
4. `LEASE_REQ` 结果（拿到，或 `BUSY` 并说明当前持有者）；
5. `SetCrtc` + `PageFlip` 干跑成功；
6. 触摸设备（仅当配置声明需要）；
7. `/dev/dri/renderD128` 与权限（`wayland` 模式）；
8. 配置与日志路径可写。

**文档**：`docs/koxide-client-setup.md` 给出四种模式的分步指引与常见故障（socket 不通、`BUSY`、seatd 冲突、modifier 不支持、分辨率不匹配）。

### 16. 手动切换与失败表现

- **入口**：Kodi 插件（`xbmcgui.Dialog().select`，内置对话框，任何皮肤都支持）+ `koxide-ctl switch`。
- **失败表现**：手动切到目标后若目标不存在/无响应，右上角显示 `Input: <name> — no signal` 5 s，然后自动切回上一个源（参考电视换源失败的行为）。
- **失效源**：切换失败的源标记为 invalid，**不再进入自动切换队列**，直到用户手动再次选择它。
- **自动化边界**：手动切换不暂停自动切换；自动切换只在“当前源消失”时发生，不会无故覆盖手动选择。

### 17. 屏幕识别：交互式配置，不让用户填 ID

用户的痛点：填 `HDMI-A-1` 或显示器型号都会蒙圈；垫片早于 Kodi 启动，早期还出现过 Kodi 选错屏。因此主副屏的识别**必须由交互式工具产生配置**。

**`koxide-setup`（TUI，交互式）**

1. 枚举 DRM 设备与连接器（EDID 名、尺寸、支持的模式、当前状态）；
2. **点亮识别**：依次在每个候选连接器上显示一个大号编号（3 s），问用户"刚才是几号屏？"——用物理反馈确定身份，不靠名字；
3. 分别确认：Kodi 主屏是几号、副屏是几号（多于两块时逐个确认）；
4. 选择副屏分辨率（默认最佳，可强制为面板报告支持的任意模式）；
5. 写入 `panel.conf`：`main_panel` / `secondary_panel`（内部记录 connector 类型 + 同类序号 + EDID 摘要），用户只看到编号与名字；
6. 校验：重启 Kodi 后垫片按配置匹配连接器，若不匹配则记录错误并进入待机，**不会**猜一个屏。

**运行位置**：Kodi 容器内（`/usr/local/bin/koxide-setup`）。需要 DRM master，所以它会提示并 `systemctl stop kodi`。

**完成后的默认行为**：配置写回成功后**自动启动 Kodi**，闭环结束；`--no-start` 可用于脚本化场景（此时由调用方负责启动 Kodi）。中途取消则恢复到运行前的状态（原本在跑就重新启动 Kodi），除非显式 `--keep-stopped`。

**与 koxide-check 的衔接**：从 F1 进入的 setup 完成后由 setup 自己启动 Kodi；`koxide-check` 只负责退出，不重复启动（`systemctl start` 幂等，但避免两条路径都写日志）。

**为什么不靠自动识别**：垫片在 Kodi 初始化之前启动，看不到"Kodi 正在用哪个连接器"；把主屏判断交给用户确认是唯一不会选错的方式。

### 18. 多副屏（v1 单屏，接口预留）

- 协议以 `panel_id` 为单位（`PANEL_INFO` / `LEASE_*` 都带），结构上支持多块副屏。
- v1 只实现单副屏（已确认）；接口按多屏预留，详见 [多副屏论证](ref/design_notes/multi-panel.md)。v2 的切换语义（按屏独立 vs 全局）仍待定。

### 19. 帧率、延迟与验收

- 默认 **30 fps** 捕获（`capture_fps=30`，可配 1–60），`koxide-setup` 最后一步让用户选择。
- 延迟**不设硬性门槛**：仪表盘/视频场景对触摸延迟不敏感，测量值只记录在验证文档里，不作为验收条件。
- 验收以“画面正确、切源正确、恢复正确”为准，不以毫秒数为门槛。

### 20. 交付、升级、日志与观测

| 项 | 决定 |
| --- | --- |
| 打包 | `tar.gz + install.sh`（不依赖发行版包管理器），提供 `koxide-install-kodi` 与 `koxide-install-client` |
| 升级 | 统一“先 stop → 替换 → start”；agent 支持 `--graceful`（先归还租约再退出） |
| 日志 | `/var/log/koxide/{panel,agent,touch}.log`，logrotate 50 MB × 5 |
| 观测 | `koxide-ctl status` 必须输出：当前源、租约序号、各源状态（active/invalid/未连接）、最近一次失败原因；`/metrics` 可选 |

### 21. 行为边界

- **只有一块屏**（没有副屏/副屏就是主屏）：垫片 MUST NOT 提供租约服务，只记日志；避免把 Kodi 主屏租走。
- **无配置**（`panel.conf` 不存在）：垫片不接管任何屏，日志提示“请运行 koxide-setup”，不自动猜测。
- **Kodi 兼容**：垫片通过 `drmModeGetResources` / `drmModeGetPlaneResources` 拦截；只要 Kodi 动态链接 libdrm 即可工作。首次拦截成功后才启动租约服务；若 Kodi 启动后未命中，`koxide-ctl status` 显示 `hook not hit` 且不提供租约。

### 22. 安全

- 控制 socket `/opt/panel/lease.sock` 权限 `0660`，属组 `koxide`；Kodi 容器与各 agent 容器都加入该组。
- 触摸注入只接受宿主桥的连接（校验源地址/peer），客户端容器不能直接注入。
- 租约只覆盖副屏的 connector/crtc/plane 三个对象，不暴露其他 KMS 资源。

### 23. 热插拔与换屏：按“角色”绑定，能自动收养就不打扰用户

Windows/macOS 的做法是：记住显示器的 EDID，插上就恢复；出现不认识的就先扩展再让你调。我们照这个思路，但把“主/副”当成角色，而不是把端口写死。

**绑定模型**

- 配置里每个 role（`main` / `secondary[panel_id]`）记录：**EDID 指纹**（厂商+型号+序列/尺寸哈希）+ 上次使用的连接器路径。
- 连接器路径只用于展示，不参与匹配；换端口不影响。

**插拔/换屏时的决策**

| 情况 | 行为 |
| --- | --- |
| 绑定的屏在位 | 直接使用，无提示 |
| 绑定的屏不在，且**恰好一个**候选副屏 | **自动收养**：更新绑定、写回配置（带备份）、日志记录，OSD 显示 `Input: <name>` |
| 绑定的屏不在，且**多个**候选 | 不猜：进入待机，提示运行 `koxide-setup --reconfigure` 或 `koxide-ctl assign <n> secondary` |
| 新屏插在与旧屏相同的端口 | 视为“绑定不在 + 单候选” → 自动收养 |
| 主屏被拔掉 | 不把副屏升为主屏：停止出租；`koxide-check` 在所有已连接屏上显示 **F1=setup / Esc=跳过** 提示；Esc 则本次启动禁用垫片、由 Kodi 自行选屏 |
| 运行中拔掉正在显示的副屏 | 立即 revoke、进待机；插回（或换成另一块单屏）后：收养完成 → 等 2 s → 若“上次源”仍有效则自动重新授给它 |

**隐藏集合（关键修正）**

垫片在 `drmModeGetResources` 里隐藏连接器，只在 **Kodi 启动那一刻**生效；Kodi 之后不会重新枚举。因此：

- 隐藏过滤**在每次 `drmModeGetResources`/`drmModeGetPlaneResources` 调用时按当前状态计算**，不是启动时冻结的名单：凡是非主屏的连接器（含运行中才插上的）都过滤掉；
- 若配置的主屏不存在：由启动前置检查 `koxide-check` 接管，**在所有已连接的屏上显示提示并要求重新 setup**，Kodi 不启动（见下）；
- 运行中主屏被拔：只停止出租；脚本重算时主屏不在则不隐藏任何连接器（交给 `koxide-check` 的提示流程）。

**主屏缺失时的行为（`koxide-check`）**

- Kodi 的 `ExecStartPre` 运行 `koxide-check`：读配置、枚举连接器、确认主屏在位；
- 主屏在位 → 立即返回，Kodi 正常启动（垫片隐藏所有非主屏连接器）；
- 主屏缺失 → 取得 DRM master，在**每一块已连接**的屏上显示提示：

  ```
  Main screen not found
  F1  = run koxide-setup
  Esc = skip (Kodi chooses the screen)
  ```

  - **F1** → 直接进入 `koxide-setup`（屏幕上的交互式配置，同时读键盘 evdev）；完成后写回配置，退出检查，Kodi 启动；
  - **Esc**（或 30 秒无输入）→ 写 `/run/koxide/disabled` 标志，退出检查，Kodi 启动；垫片在初始化时看到该标志就**完全禁用自己**（不隐藏连接器、不建租约服务），让 Kodi 自行选择屏幕；
  - 标志文件在 `/run` 下，重启即清除；用户恢复主屏后下次启动自动回到正常流程。

**收养的写入**

- 写回配置用“临时文件 + rename + 备份”，并加文件锁；写失败只保留内存态并记录，不影响本次出图。
- “上次源”与“已收养的绑定”持久化到 `/var/lib/koxide/state`；不可写时仅内存态，Kodi 重启后按配置+当前硬件重新判定。

**已知限制**

- EDID 完全相同的两块同型号屏：单候选规则下不受影响；两块同时在线且都未绑定时只能靠 `koxide-setup` 的点亮编号区分。
- Kodi 若在启动后不再调用 `drmModeGetResources`，运行中的隐藏过滤不会生效；但 Kodi 已缓存的视图本来也不包含新连接器，因此不影响。若 Kodi 会重新枚举，动态过滤即可覆盖。
- 主屏缺失时 Kodi 自身的行为不在本设计范围内。


**触摸与换屏的联动**

- 触摸设备按 `touch_match`（USB VID/PID 或名称）绑定到 **panel 角色**，不绑定 event 号；
- 换屏后若新面板没有匹配的触摸设备：触摸自动禁用并记录（不静默丢事件）；
- 同一台机器接多块带触摸的屏时，每块屏的 `touch_match` 必须不同，否则拒绝启动并提示。

**待机的适用范围**

- 待机画面只在一块**已连接**的副屏上显示；
- 没有任何副屏连接时不输出（物理上也没法输出），日志记录 `no panel`。

**多副屏的收养优先级**

- 只有**曾经绑定过**的 slot 才允许自动收养；
- 空 slot（从未配置）不参与自动收养，必须由 `koxide-setup` 或 `koxide-ctl assign` 绑定；
- 两个 slot 的绑定同时缺失时，不收养，等用户指定。

**角色互换**

- 用户把主/副屏对调（换线）时，不自动对调角色；用 `koxide-setup --reconfigure` 或两条 `koxide-ctl assign` 完成。

**免跑 setup 的重新绑定**

- `koxide-ctl screens`：列出检测到的屏幕（EDID 名、连接器、当前角色、是否 Kodi 主屏）；
- `koxide-ctl assign <n> secondary`：把第 n 块绑为副屏，立即生效并持久化；
- `koxide-setup --reconfigure`：只有在有歧义或要改分辨率/帧率时才需要。

**待机画面**

使用 PM5544 测试卡（彩条 + 中央圆 + 网格 + 灰阶），参考图见 [pm5544.png](ref/design_notes/pm5544.png)（来源：Wikimedia Commons，`File:Philips PM5544.svg`）。

### 24. 垫片的热插拔检测与自恢复

**问题（实测）**：面板在 Kodi 启动之后才插上时，垫片的初始化停留在“没有面板”，租约服务不会出现，客户端一直拿不到租约——必须手动重启 Kodi 才能恢复。

**设计**

- 垫片内部维护一个低频巡检（默认 **2 s**，可配 `hotplug_poll_ms`）：
  - 读配置里主屏/副屏连接器的 `status`（sysfs 或 `drmModeGetConnector`）；
  - 状态变化时执行与启动相同的初始化/清理流程，**不重启 Kodi**。
- **面板出现**：重新 `SetCrtc` 占屏、隐藏 plane、启动租约服务、进入待机（或直接授给上次源）。
- **面板消失**：撤销租约、停止租约服务、释放帧池；保持进程与源列表不变。
- **面板被换掉**（新 EDID）：按 §23 的收养规则处理；绑定写回、OSD 提示。
- 巡检只在主线程之外做状态判断，实际 KMS 操作仍在原来持锁的路径上，避免与 Kodi 的提交竞争。
- 巡检失败（ioctl 错误）不改变状态，只记日志并按退避继续。

**与 `koxide-check` 的分工**：`koxide-check` 只负责“启动前主屏是否存在”的提示；运行中的出现/消失由垫片巡检处理。

## 附：实验数据

详见 [最终验证](ref/verification/2026-11-20-final.md)。