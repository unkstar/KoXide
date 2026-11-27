# 使用手册

面向已经装好 KoXide 的使用者：怎么配、怎么切、怎么看日志、出问题怎么查。

安装步骤见[安装部署](installation.md)。

---

## 基本概念

| 名词 | 含义 |
|---|---|
| 垫片（shim） | `libpanelhook50.so`，`LD_PRELOAD` 进 Kodi，隐藏副屏并对客户端提供租约 |
| 面板（panel） | 被接管的那块副屏 |
| agent | 连接到垫片的一个后端客户端，有唯一名字（`wayland` / `xvfb-pipe` / `xvfb-dma` / `xorg-lease`） |
| holder | 当前持有租约的 agent |
| 租约（lease） | 内核 DRM lease，把某个连接器 + CRTC + plane 独占给一个客户端 |
| preferred | 已被请求、但还没完成交接的目标 agent |

### 切换语义

切换不是"抢"，而是**协商**：

```
请求方            垫片                        当前 holder        目标 agent
  │  switch B  →  │                              │                  │
  │              │  PAUSE(background) ────────→ │                  │
  │              │ ←──────────────── PAUSE_ACK  │                  │
  │              │  REVOKE ───────────────────→ │（停止输出，待命）  │
  │              │  create_lease + 直接交付 ─────────────────────→ │
  │              │  RESUME（让目标知道可以接）                     │
```

两个关键约定：

1. **让出方进入待命，不退出进程、不关闭控制连接**——所以它一直留在源列表里；
2. **垫片收回租约后直接把 lease 推给目标**，不需要目标重新申请（`handoff: lease pushed to …`）。

---

## 配置参考

配置文件 `/etc/koxide/panel.conf`（软链到 `/opt/panel/panel.conf`，所有容器共享）：

| 键 | 取值 | 说明 |
|---|---|---|
| `secondary_panel` | 连接器名，如 `HDMI-A-1` | 要接管的面板 |
| `main_panel` | 连接器名，如 `DP-2` | 主屏；为空表示自动识别 |
| `panel_mode` | `auto` / 固定分辨率 | 面板模式选择 |
| `osd_ms` | 毫秒 | 切换时右上角提示持续时长（默认 `3000`） |
| `capture_fps` | 1–240 | 抓帧目标帧率 |
| `pause_timeout_ms` | 毫秒 | 切源等待旧源 `PAUSE_ACK` 超时（默认 `3000`） |
| `grant_timeout_ms` | 毫秒 | 切源等待目标首帧确认超时（默认 `10000`） |
| `no_signal_ms` | 毫秒 | 切源超时显示 `NO SIGNAL` 后回退原源的停留时长（默认 `5000`） |
| `backend` | `wayland` / `xvfb+pipe` / `xvfb+dma` / `xorg+lease` | 显示容器该起哪个后端（`koxide-agent` 使用；也兼容简写 `xvfb`/`pipe`/`dma`/`xorg`） |

容器角色文件 `/etc/koxide/role`：

| 值 | 含义 |
|---|---|
| `wayland` | 该容器只跑 Wayland 后端 |
| `x` | 该容器只跑 X 后端 |

角色与 `backend` 不匹配时 `koxide-agent` 只待命，不抢租约。

其它环境变量：

| 变量 | 作用 |
|---|---|
| `KX_TOUCH_ALLOW` | `kx-xinject` 允许的触摸来源，默认 `127.0.0.1,192.168.2.10` |
| `KX_DEBUG` | 设置后 `kx-xinject` 打印每个触摸点 |
| `PANEL_TOUCH_HOST` | 宿主触摸桥的目标容器地址 |

---

## 命令参考

### koxide-ctl（在 Kodi 容器内）

```bash
koxide-ctl status                      # 面板模式、租约状态、holder、agent 列表（含 [non-preserving]/[invalid]）
koxide-ctl switch <agent> [--wait N]   # 切换到指定 agent；可选等待最多 N 秒确认上屏
koxide-ctl revoke                      # 归还租约（垫片显示待机画面）
```

`status` 里几个字段：

| 字段 | 含义 |
|---|---|
| `lease` | `free` / `active seq=N` |
| `holder` | 当前持有者名字（非会话保持后端附带 `[non-preserving]` 标记） |
| `frames` | 垫片记录的 `FIRST_FRAME` 计数（不是逐帧计数） |
| `agents` | 已注册的源，按注册顺序（`xorg-lease` 带 `[non-preserving]` 标记） |

### koxide-setup（识别与写入配置）

```bash
koxide-setup --list               # 列出连接器与 EDID 名
koxide-setup --ping HDMI-A-1 3 2  # 在连接器上闪 3 次，肉眼确认是哪块屏
koxide-setup --write              # 按参数写 panel.conf
koxide-setup --interactive        # 交互式配置
```

### koxide-agent（显示容器内）

```bash
koxide-agent serve    # 按 role + backend 启动对应后端（前台）
koxide-agent status   # 打印当前判定
koxide-agent doctor   # 自检：设备、socket、配置
```

### panel-x-backend（X 容器内）

```bash
panel-x-backend pipe|dma|xorg   # 互斥启用某个 X 后端
panel-x-backend status          # 三个单元的状态
```

它会 `enable --now` 选中的单元、`disable --now` 其余两个，所以重启后只自动拉起一个。

### 探针与回归工具

| 工具 | 用途 | 状态 |
|---|---|---|
| `koxide-regression`（PVE 宿主） | 全链路自动化回归（主屏回归、触摸不中断、T2/T4/T8、F1/F4/F7/F8 超时回退与零泄漏） | 可用（实机 `PASS=34 FAIL=0`） |
| `kx-fpsprobe --display :99` | 用 XDamage 统计某个 X display 的更新频率 | 可用（反映客户端 damage 率） |
| `kx-vblank --crtc 504` | 统计 CRTC vblank 频率 | 实验性，非 master fd 上取不到数据 |

---

## 切换操作

三种方式等价：

1. **Kodi 菜单**：`Ctrl+Alt+S` 弹出源列表，选中即切换；
2. **Kodi 轮转**：`Ctrl+Alt+Z` 直接切到列表里的下一个源；
3. **命令行**：`koxide-ctl switch <名字>`。

实测行为（2048×1536）：

- 单次切换交接约 **0.8 秒**完成；
- 切换过程中另一源**不会从列表消失**（96 次采样 0 空窗）；
- xorg 后端因为要重启 Xorg，画面出现比 pipe/dma 慢约 1 秒。

---

## 四种后端

| 后端 | 启动方式 | 特点 | 实测 |
|---|---|---|---|
| `wayland` | `panel-display` + `panel-present`（sway + wl-present） | dma-buf 直出，最接近"原生" | 60 fps |
| `xvfb+pipe` | `panel-x-pipe` | Xvfb + 帧缓冲直读 + damage 矩形 | 57–60 fps，空闲 CPU ≈14% |
| `xvfb+dma` | `panel-x-dma` | 输出走 dma-buf，少一次显存拷贝 | 58 fps |
| `xorg+lease` | `panel-xorg-present`（+ `panel-xorg-kiosk` 提供画面） | 租约 fd 直接交给 Xorg，零拷贝 | 无法用帧计数器测量，上界 60 Hz |

### 各自的注意点

- **wayland**：必须等 sway 的 socket 可用再起 presenter；`WLR_EGL_NO_MODIFIERS=1`（i915 只接受线性扫描输出）。
- **xvfb+pipe / dma**：依赖 `Xvfb -fbdir /tmp/xvfbdir`；`/dev/shm` 不足时会退到慢路径。
- **dma**：`gbm_bo_map` 是写合并内存，**不能**直接把抓帧写进去（会把容器卡死），必须经可缓存 stage 中转。
- **xorg**：每次让出都要 `SIGTERM` Xorg，拿回租约时重新 `exec`，所以切换比另外两个慢；`:1` 上没有 kiosk 时是黑屏。

---

## 触摸

链路：

```
面板触摸设备 → 宿主 panel-touch.py（EVIOCGRAB）→ TCP 9500 → 容器内 kx-xinject（X）或 wl-inject（Wayland）
```

坐标约定：报文是 `<raw_x> <raw_y> <state>`，raw 空间为 16384×9600，注入端按实际分辨率缩放。

例：注入 `512 384 1`（按下）在 2048×1536 面板上落到 `x=64, y=61`。

注意：`kx-xinject` 同一时刻只服务一个客户端，宿主桥占用期间，容器内另起的测试客户端不会立即生效。

---

## 日志与观测

| 位置 | 内容 |
|---|---|
| `/var/log/kodi-panel-shim.log`（容器 200） | 垫片：注册、租约授予/撤销、切换、handoff |
| `journalctl -u panel-present`（212） | wayland presenter |
| `journalctl -u panel-x-pipe` / `panel-x-dma`（211） | X presenter，含 `frame avg` 与 `stats flips` |
| `journalctl -u panel-xorg-present`（211） | `kx-xorg` 与 Xorg 启动日志 |
| `journalctl -u panel-touch-x` | 触摸注入连接与错误 |
| `journalctl -u panel-display` | sway |

`frame avg` 每 5 秒一条，格式：

```
frame avg: cap=3023us copy=0us flip=9892us total=12916us n=282 -> 56.4 fps
```

`cap` 抓帧+写入、`flip` 等翻页、`n` 本窗口帧数。没有变化时不会打印（说明没在浪费 CPU）。

---

## 排障

| 现象 | 原因 | 处理 |
|---|---|---|
| 菜单里没有某个源 | 该后端进程没起或没注册 | `koxide-ctl status` 看 `agents`；查对应单元日志 |
| 切换后另一项消失几秒 | 客户端让出租约时关闭了控制连接（旧版本） | 升级到保持连接的版本 |
| 切过去黑屏但 holder 正确 | 该后端没有内容源（如 xorg 的 `:1` 没有 kiosk） | 起 `panel-xorg-kiosk` |
| 停在 PM5544 | 没有 holder，垫片在放待机图 | 看 `holder` 是否为空；重新 `switch` |
| `connect failed errno=11` | 垫片监听队列被大量重连占满 | 先清理每秒重连的客户端 |
| `agent … 连续 3 次无 PONG` | 客户端不响应 `PING` | 升级客户端（现版本会回 PONG） |
| X 后端 `lease failed` 刷屏 | 在待命但没有收到 `RESUME` | 现版本有 30 秒兜底重试；持续刷说明垫片没发 RESUME |
| 画面卡住不动 | 上一帧后无 damage 且 presenter 已退出 | 查该单元是否 active；必要时 `systemctl restart` |
| 整个 X 容器无响应 | dma 路径把抓帧直接写进 gbm BO（旧版本） | 只能 `pct reboot`；升级到经 stage 中转的版本 |

---

## 协议概览

垫片与客户端之间是自定义二进制协议（见 `src/koxide/control_proto.h`）：

| 消息 | 方向 | 作用 |
|---|---|---|
| `HELLO` / `HELLO_ACK` | 双向 | 注册/握手，携带 agent 名 |
| `LEASE_REQ` | 客户端 → 垫片 | 申请租约 |
| `PANEL_INFO` | 垫片 → 客户端 | 面板分辨率与模式表 |
| `LEASE_GRANT` | 垫片 → 客户端 | 授予（带 lease fd） |
| `LEASE_REVOKE` | 垫片 → 客户端 | 撤销 |
| `PAUSE_REQ` / `PAUSE_ACK` | 垫片 ↔ 客户端 | 让出前的暂停握手 |
| `RESUME` | 垫片 → 客户端 | 你被选中，可以接手 |
| `FIRST_FRAME` | 客户端 → 垫片 | 已出首帧 |
| `PING` / `PONG` | 双向 | 存活探测 |
| `CTL_STATUS` / `CTL_SWITCH` / `CTL_REVOKE` | 控制工具 → 垫片 | `koxide-ctl` 使用 |

---

## 性能基线

条件：PVE 宿主、i915、面板 2048×1536@60Hz、`xrefresh` 制造全屏变化（属极端情况）。

| 后端 | 稳态帧率 | 抓帧 | 翻页等待 | 空闲 CPU |
|---|---|---|---|---|
| wayland | 60 fps | — | — | 低 |
| xvfb+pipe | 57–60 fps | 1.0–3.2 ms | 9.5–12.6 ms | ≈14% |
| xvfb+dma | 58 fps | 3.4 ms | 9.0 ms | ≈12% |
| xorg+lease | 无帧计数器 | — | — | ≈45%（Chromium 主导） |

日常使用（页面局部动画）比压测更轻：静态时 0 帧、CPU 只有 Xvfb/Chromium 自身占用。

---

## 已知限制

1. **xorg 后端帧率不可测**：Xorg 没有帧率工具；租约路径上 `drm_vblank_event` tracepoint 计数为 0；`glxgears` 只反映客户端不被节流。只能确认其可见刷新上界是面板 60 Hz。
2. **dma 多一次中转**：`gbm_bo_map` 是写合并内存，必须 `pread → stage → gbm_bo_write`，比 pipe 多约 0.4 ms，帧率略低。
3. **xorg 切换慢约 1 秒**：Xorg 在让出时必须退出（会失去 DRM master），拿回租约要重新启动。
4. **`kx-xinject` 单客户端**：宿主触摸桥占用期间，容器内其它客户端不会立即被处理。
5. **`kx-vblank` 不可用**：非 master fd 上 `WAIT_VBLANK` 取不到数据，保留作实验工具。
6. **多后端互斥**：同一容器同一时刻只应有一个 X 后端运行；`panel-x-backend` 已强制这一点。
