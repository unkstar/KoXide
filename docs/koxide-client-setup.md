# KoXide 副屏客户端配置指南

本文描述如何在 Kodi 主机（LXC 200）与显示客户端容器（LXC 212）上配置 KoXide 副屏，覆盖四种后端模式的搭建、切换与常见故障。

## 1. 架构与目录

```
┌─────────────────────────────┐        ┌──────────────────────────────┐
│ LXC 200（Kodi）              │        │ LXC 212（显示客户端）          │
│                             │        │                              │
│  kodi.bin                   │        │  sway / Xvfb / Xorg          │
│   └ libpanelhook50.so       │        │   └ Chromium kiosk           │
│      · 租约服务（v1 协议）    │        │                              │
│      · 待机 PM5544          │        │  presenter                   │
│      · 热插拔巡检            │        │   · wl-present               │
│  koxide-ctl / koxide-check  │        │   · kx-xvfb / kx-xorg        │
│                             │        │  koxide-agent（后端调度）      │
└──────────────┬──────────────┘        └──────────────┬───────────────┘
               │        /opt/panel（共享目录）          │
               └────────── lease.sock / panel.conf ────┘
```

要点：**presenter 可以在任意容器**，它通过共享目录里的 `lease.sock` 取得租约 fd，再用该 fd 直接操作 CRTC。

| 路径 | 说明 |
|---|---|
| `/opt/panel/panel.conf` | 唯一配置源（两个容器共享，`/etc/koxide/panel.conf` 是指向它的软链） |
| `/opt/panel/lease.sock` | 垫片租约套接字（`0660`，SEQPACKET，传 fd） |
| `/usr/local/lib/libpanelhook50.so` | 垫片（PRELOAD 进 Kodi） |
| `/usr/local/bin/koxide-ctl` | `status` / `switch <agent>` / `revoke` |
| `/usr/local/bin/koxide-setup` | 连接器枚举、点亮识别、交互式写配置 |
| `/usr/local/bin/koxide-check` | Kodi 启动前主屏检查（F1/Esc） |
| `/usr/local/bin/koxide-agent` | 按 `backend` 启停对应 presenter（`serve`/`status`/`doctor`） |
| `/var/log/koxide/agent.log` | agent 日志 |

## 2. 前置条件

1. **共享目录**：宿主上建立 `/srv/koxide/panel`，两个容器都挂载到 `/opt/panel`：

   ```bash
   mkdir -p /srv/koxide/panel && chmod 777 /srv/koxide/panel
   pct set 200 -mp0 /srv/koxide/panel,mp=/opt/panel
   pct set 212 -mp0 /srv/koxide/panel,mp=/opt/panel
   ```

   > 容器必须**停机**才能改 `mp`。改完启动后，用 `stat -c "%d %i" /opt/panel/lease.sock` 在两个容器里确认设备号/inode 一致——不一致就说明挂载没生效，presenter 会报 `connect failed errno=11/111`。

2. **DRM 设备**：显示客户端容器需要 `/dev/dri/card1`（用于租约对象）与 `/dev/dri/renderD128`（wayland/dma 模式渲染）。
3. **触摸**：宿主上的 `panel-touch.service` 读面板触摸设备（如 `event16`），通过 TCP 9500 发给显示容器；`wl-inject`（wayland）或 `kx-xinject`（X 后端）在 9500 上接收。**两者不能同时占用 9500**。

## 3. 配置项（`/opt/panel/panel.conf`）

```ini
secondary_panel = HDMI-A-1   # 副屏连接器名（空白=自动选第一个有模式的 HDMI）
main_panel =                 # 主屏连接器名；填了之后 koxide-check 会校验它是否在位
panel_mode = auto            # auto 或 WxH（如 2048x1536）
osd_ms = 3000                # 切源角标显示时长
capture_fps = 60             # 帧率上限
backend = wayland            # wayland | xvfb+pipe | xvfb+dma | xorg+lease
```

改完配置后重启对应服务生效：`systemctl restart koxide-agent`（X 后端）或 `systemctl restart panel-present`（wayland）。

## 4. 四种后端

### 4.1 `wayland`（推荐，默认）

- **组成**：`panel-display.service`（sway headless + wl-inject + Chromium）+ `panel-present.service`（`wl-present`）；
- **路径**：sway 渲染 → `zwlr_export_dmabuf_v1` 导出 dma-buf → presenter `AddFB2` → `PageFlip`（零拷贝）；
- **优势**：60fps 满帧、presenter 崩溃重启不丢会话、支持触控；
- **环境变量**（`panel-display.sh` 内）：`WLR_BACKENDS=headless`、`WLR_RENDERER=gles2`、`WLR_EGL_NO_MODIFIERS=1`、`WLR_RENDER_DRM_DEVICE=/dev/dri/renderD128`。

### 4.2 `xvfb+pipe`

- **组成**：`Xvfb :99` + Chromium + `kx-xvfb`；
- **路径**：`XShmGetImage` 取根窗口 → 拷进 DRM dumb buffer → `PageFlip`；
- **适用**：需要跑任意 X 应用、又不想让 X 直接吃租约；
- **代价**：多一次整帧拷贝，实测约 10fps（`--fps 15` 配置下）。

### 4.3 `xvfb+dma`

- 同 `xvfb+pipe`，但扫描输出缓冲由 **GBM dma-buf**（renderD128、linear）分配并 `AddFB2WithModifiers` 导入；
- 用于验证 dma-buf 路径，为后续 GPU 零拷贝合成铺路；画面与 `xvfb+pipe` 一致。

### 4.4 `xorg+lease`

- **组成**：`kx-xorg` 取得租约后 `exec Xorg :1 -masterfd <fd>`，Xorg 直接驱动租约 CRTC；
- **路径**：完全零拷贝，延迟最低；
- **限制**：**切走即丢会话**（Xorg 与客户端都要重建），且 spec 定位为“不需要触控”的场景（触控仍可用 XTest 注入，但不是原生路径）。

## 5. 切换后端

### 5.1 按配置切换（产品方式）

```bash
sed -i "s/^backend.*/backend = xorg+lease/" /opt/panel/panel.conf
systemctl restart koxide-agent
koxide-agent status          # backend / fps / 当前 presenter / 租约
/usr/local/bin/koxide-ctl status | grep -E "lease|holder"
```

### 5.2 按 agent 名直接切换（调试方式）

```bash
/usr/local/bin/koxide-ctl switch wayland      # 或 xvfb-pipe / xorg-lease
```

垫片收到切换请求后：`PAUSE` 请求 → 等待 `PAUSE_ACK`（最多 3s）→ `drmModeRevokeLease` → 归还 CRTC 给自己 → 把租约授予目标 agent。已注册但没拿到租约的 agent 会持续重试（`NACK BUSY`），所以切换是“先撤销再授予”，不需要排队。

## 6. 校验与自检

```bash
/usr/local/bin/koxide-agent doctor
/usr/local/bin/koxide-ctl status
/usr/local/bin/koxide-setup --list
```

`koxide-check` 在 Kodi 启动前运行：`main_panel` 缺失时在所有已连接屏上显示 `MAIN SCREEN NOT FOUND` / `F1 = RUN KOXIDE-SETUP` / `ESC = SKIP`；F1 进交互配置，Esc 或 30 秒超时写 `/run/koxide/disabled` 让垫片本次启动不接管。

## 7. 常见故障

| 现象 | 原因 | 处理 |
|---|---|---|
| presenter `connect failed errno=11`（EAGAIN） | 套接字没共享（212 的 `/opt/panel` 是独立 tmpfs） | 按 §2.1 检查 `stat` 的设备号/inode |
| presenter `connect failed errno=111`（ECONNREFUSED） | 套接字是残留文件，垫片没在跑 | 重启 Kodi；确认垫片日志有 `lease server v1 on ...` |
| 客户端 `hello poll timeout` | 客户端没 `poll` 就直接 `recv`，而协议实现用 `MSG_DONTWAIT` | 客户端在 `recv` 前必须 `poll(POLLIN)` |
| 切换后画面黑 | 目标 presenter 没启动 / X 客户端没起来 | `koxide-agent status`；X 后端下确认 `DISPLAY=:x chromium` 已启动 |
| X 后端触摸无响应 | 触摸桥（9500）被 `wl-inject` 占用，或注入器指向了别的 display | 停 `wl-inject`，用 `kx-xinject :99 9500`（或 `:1`） |
| sway 报 ` Failed to get backend DRM FD ` | 残留的 Xorg/kx-xorg/kx-xvfb 占着 DRM 设备 | ` pkill -9 -f 'Xorg :1' `、` pkill -9 -f kx-xorg `、` pkill -9 -f kx-xvfb `，再重启 ` panel-display ` |
| presenter ` wayland connect failed ` 且 /tmp/xdg 里有多个 wayland-1.lock | 旧的 sway 实例残留 | 停 panel-present 与 panel-display，` pkill -9 -f sway `，` rm -rf /tmp/xdg `，再按 display→present 顺序启动 |
| panel-display 反复重启（日志 ` sway exited `） | 旧脚本用 ` pgrep -x sway ` 判活，匹配失败即退出 | 使用 ` wait \\$SWAY_PID ` 版本（0.9.1 起） |
| X 容器里 Xvfb 每几秒退出（rc=0） | 遗留的 panel-kiosk.service / touch-inject.service 在重启循环并 pkill X | ` systemctl disable --now panel-kiosk touch-inject ` |
| dma 模式报 open renderD128 errno=2 | X 容器没有 DRM 渲染节点 | 停机后 ` pct set <ct> -dev0 /dev/dri/renderD128,gid=<render组> `，再启动 |
| 触控某天全部失效 | 宿主触摸桥脚本语法错误/未启动 | ` python3 -m py_compile /usr/local/sbin/panel-touch.py `；` systemctl status panel-touch ` |
| 面板喇叭不定期爆响 | 主机 `snd_hda_intel power_save=1`，HDMI 编解码器反复挂起/唤醒 | `echo 0 > /sys/module/snd_hda_intel/parameters/power_save`，并写 `/etc/modprobe.d/snd-hda-intel-no-ps.conf` |
| sway 起不来 / 无 dma-buf | i915 只接受 linear 扫描输出 | 保持 `WLR_EGL_NO_MODIFIERS=1` |
| 垫片日志 `hide plane ... from Kodi` 后无租约 | Kodi 占用了副屏 CRTC | 确认 `secondary_panel` 配置与实际连接器一致 |

## 8. 日志位置

| 文件 | 内容 |
|---|---|
| `/var/log/kodi-panel-shim.log`（200） | 垫片：连接器匹配、租约、撤销、热插拔 |
| `/var/log/panel-present.log`（212） | wayland presenter：租约、SetCrtc、帧率统计 |
| `/var/log/koxide/agent.log`（212） | agent：后端选择与 presenter 起停 |
| `/var/log/kx-inject.log` / `kx-xinject.log`（212） | 触摸注入 |
| `/var/log/panel-present.log` / `sway.log` / `chromium.log`（212） | 显示服务器 |

## 切换协议（后台/恢复）

垫片与客户端约定：**让出显示器的容器自行进入后台（停止输出、停止申请租约），收到前台通知再重新申请**。

| 消息 | 方向 | 语义 |
|---|---|---|
| PAUSE_REQ | 垫片 → 客户端 | 停止扫描输出；reason=background 时同时停止申请租约 |
| PAUSE_ACK | 客户端 → 垫片 | 已进入后台 |
| RESUME | 垫片 → 客户端 | 你被选中，可以申请租约 |
| PING/PONG | 双向 | 存活探测（连续 3 次无 PONG 才清理） |

垫片在以下时机发消息：CTL_SWITCH 时向目标发 RESUME；授予成功后向其他源广播 PAUSE(background)；租约变空且无 preferred 时广播 RESUME；每 3 秒向非持有者发 PING。

**客户端必须应答 PING**，否则等待租约期间会被判定无响应并清理，导致切换找不到目标。

## 排障经验

| 现象 | 原因 | 处理 |
|---|---|---|
| 列表里同名源出现很多条 | 客户端 NACK 后关闭重连，或遗留旧进程 | 客户端 NACK 后保持连接；清理旧进程 |
| switch 被拒绝但不报错 | 错误输出在 stderr | 检查 koxide-ctl switch 的 stderr |
| 租约空闲但谁都拿不到 | preferred 残留（目标已消失） | 垫片在 LEASE_REQ 时校验并清除 |
| connect failed errno=11 | 垫片监听队列被重连风暴塞满 | 先清理每秒重连的客户端 |
| 旧 panel-kiosk.service 仍在跑 | 早期单脚本栈未禁用 | systemctl disable --now panel-kiosk |
| wayland-1 socket 存在但连不上 | sway 已死，socket 是残留 | 重启 panel-display 再起 panel-present |
| SetCrtc 返回 EINVAL | 用了伪造的 drmModeModeInfo | 从 connector 读真实 mode |
| PageFlip 返回 ENOENT | 租约 fd 上翻页不被支持 | 退化为 drmModeSetCrtc 刷新 |
| --no-shm / --dma 段错误 | img 为 NULL 仍被解引用 | 判空并回退 XGetImage 路径 |
| xvfb+dma 在容器内崩溃 | 容器只有 renderD128、无 card 设备 | 需要真实 DRM card；gbm 失败时明确报错 |

## 各后端的实测结论（新协议下）

| 后端 | 启动方式 | 备注 |
|---|---|---|
| wayland | panel-present + wl-present --name wayland | 双向往返稳定，60fps |
| xvfb+pipe | kx-xvfb --display :99 --fps 20 --no-shm | 需真实 mode，PageFlip 失败时退化 SetCrtc |
| xorg+lease | kx-xorg --display :1 | supervisor 循环：撤销时停 Xorg，切回自动重启 |
| xvfb+dma | kx-xvfb --display :99 --dma --no-shm | 必须加 --no-shm，否则容器 /dev/shm 不足会 shmget failed |

容器需要透传 DRM 卡（`pct set 211 -dev1 /dev/dri/card1,gid=104`），GBM 优先打开 card1。

## 已知遗留

- `panel-present` 快速重启时，垫片列表会短暂出现多条同名记录（去重会保护持有者，不影响功能）；
- 重启顺序必须是 `panel-display` → 等 socket 可用 → `panel-present`，否则 presenter 连不上 stale sway socket。

## 切换时延与去重（实测）

- 目标客户端掉线瞬间发起的切换**不再被拒绝**：垫片把目标排队（`preferred` + 15 秒 deadline），目标重新注册时立即收到 `RESUME`；实测切回 wayland **1 秒内**完成（此前约 10 秒）。
- 垫片按名字去重，同名旧连接在注册时被清理（跳过当前持有者）；`wl-present` 只保持一条连接，避免 NACK 后反复注册。

## 常驻服务（211）

| 单元 | 作用 |
|---|---|
| panel-xvfb | Xvfb :99 |
| panel-kiosk-x | Chromium kiosk |
| panel-x-present | kx-xvfb（agent 名 xvfb-pipe） |
| panel-touch-x | 触摸注入 |
| panel-xorg-present | kx-xorg（agent 名 xorg-lease） |

三个 agent 同时在线时，Kodi 快捷键菜单会列出 wayland / xvfb-pipe / xorg-lease。
## 性能实测（2026-11-26，211 容器，面板 2048×1536@60Hz）

| 后端 | 稳态帧率 | 抓帧耗时 | 空闲 CPU | 备注 |
|---|---|---|---|---|
| xvfb+pipe | 57–60 fps | 1.0–3.2 ms | ≈14%（Xvfb+Chromium） | 静态页面时不抓帧 |
| xvfb+dma | 58 fps | 3.4 ms | ≈12% | 需经 stage 中转，用 `gbm_bo_write` 写入 |
| xorg+lease | 无法用帧计数器测量 | 无抓帧路径 | ≈45%（Chromium 主导） | 渲染直驱 CRTC |

### xorg 后端为何测不出帧率

- Xorg 本身没有帧率计数器或统计输出（`-fakescreenfps` 只属于 Xvfb）；`-logverbose` 只增加模式设置日志，不含逐帧信息。
- 内核 tracepoint `drm/drm_vblank_event*` 在租约路径上**不产生事件**（实测：xorg 持屏 + `xrefresh` 压测 5 秒，事件数 0），因此也无法从宿主侧统计。
- `glxgears` 在 `:1` 上显示 7760–7890 FPS（软件渲染、不受 vsync 限制），只能说明客户端不被节流，不能代表上屏帧率。
- 结论：xorg 后端的可见刷新率上界是**面板刷新率（60Hz）**，实际取决于 Xorg 的提交与合成速度，目前只能用主观流畅度与 CPU 占用评估。

### 运维与安全（已验证）

| 项 | 实测 |
|---|---|
| 租约套接字权限 | `srw-rw---- root koxide /opt/panel/lease.sock`（0660），组 `koxide` gid 1000 |
| 触摸注入来源 | `kx-xinject` 允许列表默认 `127.0.0.1,192.168.2.10`，其他来源拒绝 |
| 触摸链路 | 停掉宿主桥后从 211 注入 `512 384 1`（raw 16384×9600），指针落到 `x:64 y:61`，与缩放公式一致 |
| 无配置 | 无 `/etc/koxide/panel.conf` 时不接管（日志 `no config … not taking over`） |
| 单屏 | 只有一个连接器时不出租（日志 `single display (N), not offering lease service`） |
| 手动禁用 | 存在 `/run/koxide/disabled` 时不接管 |
| 停止超时 | `panel-x-pipe` / `panel-x-dma` 增加 `TimeoutStopSec=5`，避免异常时 stop 卡住 |
| 帧缓冲偏移 | 改为解析 XWD 头（`header_size + ncolors*12`，实测 3232），不再依赖"文件大小 − w×h×4"推算 |

### 开机自启（已验证）

`panel-x-backend` 会对选中的单元执行 `enable --now`、对其余执行 `disable --now`。实测重启 211 后：只有 `panel-xvfb + panel-kiosk-x + panel-touch-x + panel-x-pipe` 自动启动，`panel-x-dma` / `panel-xorg-present` 保持 inactive；单元内的 `--fps 60 --fbdir /tmp/xvfbdir` 参数在重启后保留。

### 优化手段

1. `Xvfb -fbdir /tmp/xvfbdir` 导出帧缓冲，`pread` 直读，绕开 `XShmGetImage` 的协议往返；
2. `XDamage` 只取变化矩形，按行段局部 `pread`/写入，无变化时整帧跳过；
3. 删除每帧一次的整屏 `memcpy`（`bufs[next] = bufs[cur]`）；
4. 配速改为 `clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME)` 绝对截止时间，消除 `usleep` 漂移。

### 性能相关故障

| 现象 | 原因 | 处理 |
|---|---|---|
| 加 `--fbdir` 后整个 211 卡死，`pct exec` 无响应 | 直接把 `pread` 写进 `gbm_bo_map` 的写合并内存 | 先读入可缓存 stage，再 `gbm_bo_write` 写入 BO；已回滚过一次并重写 |
| XShm 路径启动即 SEGV | `XShmCreateImage` 失败后仍解引用 `img` | 逐级判空并回退 `XGetImage` |
| Kodi 重启后 X presenter 永久待命、菜单里消失 | 待命等待无超时，垫片重启后的死连接不产生可识别错误 | `kx_wait_resume` 加 30 秒超时；`kx_lease_req` 发送失败返回 -2 触发重连 |
| 切换后另一项从菜单消失数秒 | `wl-present` 让出租约后 `close(s)` | 保持控制连接，仅 `close(drmfd)` |

