# 使用与运维手册

本文面向已完成安装的用户，涵盖日常配置、统一命令、四种后端特性、触摸自动路由、日志排障与性能基线。

安装步骤见 [安装部署指南](installation.md)。

---

## 1. 核心概念与切源语义

| 名词 | 含义 |
|---|---|
| 垫片（shim） | `libkoxide-panel.so`，通过 `LD_PRELOAD` 注入 Kodi，隐藏副屏并提供 DRM 租约服务 |
| 面板（panel） | 被 KoXide 接管的副屏 |
| agent | 连接到 `/opt/panel/lease.sock` 的显示源进程，拥有唯一源名（如 `wayland`、`xvfb-pipe`） |
| holder | 当前持有 DRM 租约并在副屏上输出画面的 agent |
| 租约（lease） | 内核 DRM lease，将副屏的连接器 + CRTC + plane 独占授予一个显示源 |

### 纯 Pull 协商切源与失败回退

```
请求方            垫片（Kodi 内）              旧 holder            新目标 agent
  │ switch B ──→ │                              │                      │
  │              │ PAUSE_REQ(switch) ─────────→ │                      │
  │              │ ←───────────── PAUSE_ACK     │（停止翻页，保持连接）   │
  │              │ LEASE_REVOKE ──────────────→ │                      │
  │              │ RESUME ───────────────────────────────────────────→ │
  │              │ ←────────────────────────────── LEASE_REQ           │
  │              │ LEASE_GRANT (SCM_RIGHTS fd) ──────────────────────→ │
  │              │ ←────────────────────────────── FIRST_FRAME         │
  │              │ OSD_SHOW ("B") ───────────────────────────────────→ │
```

- **会话保持**：`wayland` / `xvfb-pipe` / `xvfb-dma` 让出租约时不断开控制连接，不重启桌面/浏览器，始终保留在切源菜单中。
- **并发串行化**：切源事务进行中收到第二个切换请求会立即返回 `NACK (BUSY)`，避免并发竞争。
- **超时与自动回退**：
  - 旧源超过 `pause_timeout_ms`（默认 3s）不应答 `PAUSE_ACK` → 强制撤销租约；
  - 新源超过 `grant_timeout_ms`（默认 10s）未接手或未上报 `FIRST_FRAME` → 撤销租约、将该源标记为 `[invalid]`、副屏显示 `INPUT: <name> - NO SIGNAL` 停留 `no_signal_ms`（默认 5s），随后自动回退到原源；
  - 手动再次切向该源时会自动清除 `[invalid]` 标记重试。

---

## 2. 双层配置文件

KoXide 将**硬件/全局策略**与**每容器显示源参数**清晰拆分为两份文件：

### 2.1 全局共享配置：`/etc/koxide/panel.conf`（软链至 `/opt/panel/panel.conf`）

由 Kodi 容器与各显示源共享，建议通过 `koxide setup` 生成：

| 键 | 默认值 | 说明 |
|---|---|---|
| `secondary_panel` | 空（自动选 HDMI） | 副屏连接器名，如 `HDMI-A-1` |
| `main_panel` | 空 | Kodi 主屏连接器名（如 `DP-2`）；填写后 `koxide-check` 在 Kodi 启动前校验主屏在线 |
| `panel_mode` | `auto` | `auto` 使用面板首选模式，或指定 `WxH` |
| `osd_ms` | `3000` | 切源后右上角角标显示时长（毫秒） |
| `capture_fps` | `60` | 默认抓帧上限（1–240） |
| `pause_timeout_ms` | `3000` | 切源等待旧源 `PAUSE_ACK` 超时（毫秒） |
| `grant_timeout_ms` | `10000` | 切源等待新源首帧确认超时（毫秒） |
| `no_signal_ms` | `5000` | 切源失败显示 `NO SIGNAL` 停留时长（毫秒） |

### 2.2 每容器独立配置：`/etc/koxide/display.conf`

由 `koxide deploy display` 自动写入，各显示源容器独立维护互不干扰：

| 键 | 示例 | 说明 |
|---|---|---|
| `SOURCE_NAME` | `wayland` / `xvfb-pipe` | 显示源名称（同时决定 Wayland 触摸 socket 名 `touch-<SOURCE_NAME>.sock`） |
| `BACKEND` | `wayland` / `xvfb-pipe` / `xvfb-dma` / `xorg-lease` | 本容器运行的后端类型 |
| `PANEL_URL` | `http://127.0.0.1/panel/index.html` | Kiosk 浏览器打开的页面地址 |
| `UI_SCALE` | `2` | Wayland 输出缩放倍率 |
| `CAPTURE_FPS` | `auto` 或数字 | `auto` 继承 `panel.conf` 的 `capture_fps` |
| `PANEL_MODE` | `auto` 或 `WxH` | `auto` 动态向垫片查询真实面板分辨率（`koxide-ctl status`） |

> 换接不同分辨率的副屏后，所有显示源脚本（sway、Xvfb、Chromium、presenter）会在下次启动时通过 `/usr/local/lib/koxide-common.sh` 自动适配新尺寸，无需手工修改脚本或单元文件。

---

## 3. 命令参考

### 3.1 宿主机统一入口：`koxide`

```bash
koxide status [--kodi 200]                  # 查看宿主 DRM、垫片租约、触摸路由与共享 socket
koxide doctor [--kodi 200] [--display 211,212] # 全链路健康体检
koxide switch <name> [--wait 5] [--kodi 200]   # 切换副屏源并等待确认上屏
koxide revoke [--kodi 200]                  # 归还租约，副屏切至 PM5544 待机画面
koxide setup [--kodi 200]                   # 交互式同时点亮全部屏幕编号配置 panel.conf
koxide deploy api [--port 8790] [--allow CIDR] # 部署跨容器 HTTP 控制 API（默认仅 localhost）
koxide upgrade [--kodi 200] [--display 211,212] [--graceful]  # 一键升级全集群
koxide test                                 # 运行全链路自动化回归测试
```

### 3.2 容器内工具

- **Kodi 容器（200）**
  - `koxide-ctl status | switch <name> [--wait N] | revoke`
  - `koxide-setup --list`：列出 DRM 设备、连接器、EDID 名称与首选模式
  - `koxide-setup --identify [secs]`：同时点亮所有已连接屏幕显示大号编号
  - `koxide-setup --interactive`：同时点亮编号交互配置并原子写入 `panel.conf`
  - `koxide-setup --ping <conn> [num] [secs]`：单屏点亮验证
  - `koxide-check`：Kodi 启动前主屏在位检查（缺失时在全部屏幕提示，按 `F1` 进配置，`Esc` 或 30s 超时写 `/run/koxide/disabled` 临时跳过）
- **显示源容器（211 / 212）**
  - `koxide-agent status | doctor`：查看本容器 `display.conf` 解析结果与本地自检
  - `panel-x-backend pipe | dma | xorg | status`：在 X 容器内互斥切换 X 后端
  - `koxide-bench`：从 `journalctl` 汇总各后端帧率与帧时间

---

## 4. 四种后端与性能基线

测试条件：PVE 9 + `i915`、副屏 `2048×1536@60Hz`、全屏高频变化压测：

| 后端 | 服务单元 | 稳态帧率 | 空闲 CPU | 会话保持 | 说明 |
|---|---|---|---|---|---|
| `wayland` | `panel-display` + `panel-present` | 60 fps | 低 | 是 | dma-buf 零拷贝直出，`WLR_EGL_NO_MODIFIERS=1` |
| `xvfb-pipe` | `panel-x-pipe` | 57–60 fps | ≈14% | 是 | Xvfb `-fbdir` + XDamage 脏区直读搬运 |
| `xvfb-dma` | `panel-x-dma` | 58 fps | ≈12% | 是 | GBM dma-buf 扫描输出，经可缓存 stage 缓冲避免写合并卡顿 |
| `xorg-lease` | `panel-xorg-present` + `panel-xorg-kiosk` | 上界 60 Hz | ≈45% | **否** | 租约直交 `Xorg -masterfd`，让出时退出 Xorg，切换慢约 1s |

- 静态画面时 `xvfb-pipe` / `xvfb-dma` 零抓帧，不空转消耗 CPU。
- `xorg-lease` 在 `koxide-ctl status` 与 Kodi 插件中会明确标记 `[non-preserving]`，切换前提示会话将重置。

---

## 5. 触摸自动路由

### 链路与安全模型

```
副屏触摸屏 (/dev/input/eventX)
  └─► 宿主 panel-touch.py (EVIOCGRAB 独占)
        ├─ 每 0.5s 查询 /opt/panel/lease.sock (KXP_CTL_STATUS) 获取当前 holder
        └─ 连接共享 Unix Socket：
             · Wayland 源：/opt/panel/touch-<SOURCE_NAME>.sock → wl-inject (virtual-pointer)
             · X 后端源：  /opt/panel/touch-x.sock            → kx-xinject (XTest)
```

- **权限与鉴权**：所有触摸 Unix socket 均为 `0660 root:koxide`，服务端通过 `SO_PEERCRED` 强制校验对端 `uid == 0`（仅允许宿主机 root 触摸桥连接）。
- **实时路由状态**：宿主机 `/run/koxide-touch-route` 实时记录当前 `holder=` 与 `target=`，可通过 `koxide status` 查看。
- **坐标映射**：协议报文化为 `<raw_x> <raw_y> <down>`（硬件量程 `16384×9600`），注入端按当前输出尺寸等比缩放。
- **兼容模式**：若因特殊拓扑需要跨网络 TCP 注入，可在服务端显式加 `--port 9500` 并通过 `KX_TOUCH_ALLOW` 配置逗号分隔精确 IP 白名单，在宿主机通过 `PANEL_TOUCH_HOST` 指定目标 IP。

---

## 6. 跨容器 HTTP 控制接口（`koxide-api`）

通过 `koxide deploy api --allow <CIDR>` 在宿主机部署（默认端口 `8790`，配置文件 `/etc/default/koxide-api`）：

- **安全边界（Fail-Closed）**：内网免鉴权，但**必须显式配置 `KOXIDE_API_ALLOW_CIDR`**（例如 `192.168.2.0/24`）；未配置时默认仅监听 `127.0.0.1` 且仅放行回环地址，越权 IP 返回 `403 Forbidden`。
- **CORS 与 Chromium 私有网络支持**：自动响应 `OPTIONS` 预检并附带 `Access-Control-Allow-Private-Network: true`，容器内 `127.0.0.1` 网页可直接 `fetch` 宿主机 API。

| 方法与路径 | 说明 |
|---|---|
| `GET /` | 内置 Web 调试与切换控制台（`KOXIDE_API_DEBUG_UI=0` 可关闭） |
| `GET /api/v1/health` | 健康检查（含 `shim_ready` 与生效的 `allow_cidrs`） |
| `GET /api/v1/status` | 查询副屏分辨率、租约、当前 `holder`、`agents[]`（含 `session_preserving`/`invalid`）与 `touch_route` |
| `POST /api/v1/switch` | 切源：`{"target": "xvfb-pipe", "wait": 5}`（`wait` 可选，同步等待上屏确认；并发冲突返回 `409`） |
| `POST /api/v1/cycle` | 一键轮转到下一个有效源（自动跳过 `invalid`）：`{"wait": 5}` |
| `POST /api/v1/revoke` | 归还租约，副屏切至 PM5544 待机图 |

> **Home Assistant 集成**：仓库提供零 HACS 依赖的悬浮切源微件 [koxide-switcher.js](../panel/homeassistant/koxide-switcher.js) 与 `configuration.yaml` 示例片段 [configuration-snippet.yaml](../panel/homeassistant/configuration-snippet.yaml)，全部控制经 HA 后端 `rest` + `rest_command` 完成，支持右上角悬浮下拉切源且不占网格。

---

## 7. 日志与排障

### 日志位置

| 位置 | 内容 |
|---|---|
| `/var/log/koxide/panel.log`（Kodi 容器） | 垫片日志：初始化、隐藏过滤、租约授予/撤销、切源超时回退、热插拔（已配置 `/etc/logrotate.d/koxide` 50M×5 轮转） |
| `journalctl -u panel-present` / `panel-display`（Wayland 容器） | `wl-present` 与 sway 日志 |
| `journalctl -u panel-x-pipe` / `panel-x-dma` / `panel-xorg-present` / `panel-touch-x`（X 容器） | X 后端呈现与触摸注入日志（含每 5s 一条 `frame avg` 统计） |
| `journalctl -u panel-touch`（PVE 宿主机） | 触摸设备枚举、grab 与自动路由切换记录 |

### 常见排障

| 现象 | 排查与处理 |
|---|---|
| 任何连接或启动异常 | 先在宿主机执行 `koxide doctor` 与 `koxide status`，90% 的挂载/权限/服务问题会直接定位 |
| 重启宿主机后 Kodi 跑到了副屏上、主屏黑屏 | 通常是共享目录 `/opt/panel` 被误挂在 `tmpfs` 内存盘上，重启后 `panel.conf` 丢失导致垫片退避；运行 `koxide doctor` 会直接标出 `tmpfs` 与重复挂载，改为磁盘持久目录（如 `/srv/koxide/panel`）并重新写入 `panel.conf` 即可 |
| 源列表缺少某个后端 | 在对应显示容器查 `koxide-agent doctor` 及 `journalctl -u panel-present` / `panel-x-pipe` |
| 切源后出现 `NO SIGNAL` 并自动回退 | 查看 `/var/log/koxide/panel.log` 中 `switch timeout` 记录，检查目标源是否卡死或未出首帧；修复后再次 `koxide switch <name>` 自动清除 `[invalid]` |
| 副屏停在 PM5544 测试图 | 当前无活跃 holder，检查 `koxide status` 中 `agents` 列表并 `koxide switch <name>` |
| 触摸无响应或未跟随切源 | 运行 `koxide status` 确认 `panel-touch` 为 `active`、`/run/koxide-touch-route` 指向当前源 socket，且 `/opt/panel/touch-*.sock` 权限为 `0660` |
| 触摸点击误触 Kodi 界面 | 检查 Kodi 容器是否透传了整个 `/dev/input`，如是则把触摸设备对应 `eventX` 绑定到 `/dev/null` |
| `koxide-check` 拦截 Kodi 启动 | 说明 `panel.conf` 中配置的 `main_panel` 未连接；在屏幕提示界面按 `F1` 重新认屏，或按 `Esc` 临时跳过 |

---

## 8. 协议概览与已知限制

控制协议定义在 [control_proto.h](../src/koxide/control_proto.h)（`AF_UNIX` + `SOCK_SEQPACKET`，小端二进制帧 + `SCM_RIGHTS` 传递 lease fd），涵盖 `HELLO`/`HELLO_ACK`、`PANEL_INFO`、`LEASE_REQ`/`LEASE_GRANT`/`LEASE_REVOKE`、`PAUSE_REQ`/`PAUSE_ACK`/`RESUME`/`FIRST_FRAME`、`OSD_SHOW`、`PING`/`PONG` 与 `CTL_STATUS`/`CTL_SWITCH`/`CTL_REVOKE`。

### 已知限制

1. **`xorg-lease` 帧率不可通过计数器量化**：Xorg 无内置翻页计数，租约路径上 `drm_vblank_event` 计数为 0，仅确认刷新上界为面板 60 Hz；且让出租约时需重启 Xorg，切换慢约 1 秒。
2. **`xvfb-dma` 需经可缓存中转缓冲**：`gbm_bo_map` 为写合并内存，必须 `pread → stage → gbm_bo_write` 中转，帧率与 `xvfb-pipe` 接近（58 fps）。
3. **`kx-xinject` 单连接服务**：宿主触摸桥连接期间，容器内另起的测试客户端需等待当前连接释放。
4. **`kx-vblank` 为实验工具**：在非 master fd 上 `WAIT_VBLANK` 无法采样，仅保留作排障参考。
