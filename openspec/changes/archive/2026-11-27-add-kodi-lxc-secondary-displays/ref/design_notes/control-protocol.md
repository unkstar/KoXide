# 控制协议（二进制，v1 草案）

**状态**：P0 决议记录。用于垫片（出租方）与后端进程（承租方）之间的租约与切换控制。
**传输**：`AF_UNIX` / `SOCK_SEQPACKET`，路径 `/opt/panel/lease.sock`；fd 通过 `SCM_RIGHTS` 随消息传递。

## 1. 帧格式

所有整数小端。头部固定 16 字节：

| 偏移 | 类型 | 字段 | 说明 |
| --- | --- | --- | --- |
| 0 | u32 | magic | `0x4B4F5850`（"KOXP"），不匹配立即断开 |
| 4 | u8 | version | 协议主版本，当前 `1` |
| 5 | u8 | type | 消息类型（见 §3） |
| 6 | u16 | flags | 保留，0 |
| 8 | u32 | req_id | 请求序号，响应必须回填 |
| 12 | u32 | length | payload 字节数（不含头），上限 4096 |

> **多副屏预留**：`LEASE_REQ` / `LEASE_GRANT` / `PAUSE_*` / `OSD_SHOW` / `PANEL_INFO` 的 payload 首字段统一为 `u16 panel_id`。v1 固定为 0；这样 v2 支持多块副屏时不必改帧格式。

版本不匹配时回 `NACK/BAD_VERSION` 并携带自己支持的范围，然后断开。未知 `type` 回 `NACK/UNKNOWN_TYPE`，不崩溃。

## 2. 字符串与结构

- 字符串：`u8 len` + UTF-8 字节，`len` 不含自身，上限 63。
- 能力位（`caps`）：bit0 会话保持，bit1 支持触摸，bit2 支持热切换，bit3 直接驱屏（`xorg+lease`）。

## 3. 消息

| type | 名称 | 方向 | payload |
| --- | --- | --- | --- |
| 0x01 | HELLO | C→S | u16 min_ver, u16 max_ver, u32 caps, str name |
| 0x02 | HELLO_ACK | S→C | u16 ver, u32 caps, str backend, u8 session_preserving |
| 0x10 | LEASE_REQ | C→S | u16 panel_id, u16 backend_id, u16 want_w, u16 want_h |
| 0x11 | LEASE_GRANT | S→C | u16 panel_id, u32 conn_id, u32 crtc_id, u32 plane_id, u32 lease_seq, u32 mode_index + fd |
| 0x12 | LEASE_REVOKE | S→C | u32 reason |
| 0x13 | LEASE_RELEASE | C→S | u32 lease_seq（主动归还） |
| 0x20 | PAUSE_REQ | S→C | u32 timeout_ms |
| 0x21 | PAUSE_ACK | C→S | u32 last_frame_seq, u8 accepted |
| 0x22 | GRANT | S→C | u32 lease_seq |
| 0x23 | RESUME | S→C | u32 lease_seq |
| 0x24 | FIRST_FRAME | C→S | u32 lease_seq, u32 frame_seq |
| 0x30 | ACK | 双向 | u32 req_id, u16 status |
| 0x31 | NACK | 双向 | u32 req_id, u16 error, str detail |
| 0x32 | STATE | S→C | u32 lease_seq, u16 state, u16 backend_id, u32 frame_seq |
| 0x33 | PING | 双向 | 空 |
| 0x34 | PONG | 双向 | 空 |
| 0x40 | PANEL_INFO | S→C | u16 panel_id, u16 w, u16 h, u16 mode_count, 重复{ u16 w, u16 h, u16 refresh } |
| 0x41 | OSD_SHOW | S→C | u16 panel_id, u32 duration_ms, str text |

`status`/`error` 取值：0 OK，1 BUSY，2 BAD_VERSION，3 UNKNOWN_TYPE，4 NO_SUCH_BACKEND，5 REVOKED，6 TIMEOUT，7 PANEL_GONE，8 KMS_BUSY，9 MODE_UNSUPPORTED，10 NOT_READY，11 INTERNAL，12 NO_PANEL。

## 4. 状态机（承租方视角）

`IDLE → HELLO → READY → LEASE_REQ → GRANTED →（SetCrtc + 首帧）→ ACTIVE → PAUSE_ACK → PAUSED → REVOKE → IDLE`。

- `GRANTED` 起 10 s 内未上报 `FIRST_FRAME`，出租方按失败处理（§5 F2）。
- `PAUSED` 期间 MUST NOT 提交 KMS，但 MUST 保持进程与会话。
- `REVOKE` 后 MUST 释放帧池、关闭 lease fd；会话保持型后端进入 `IDLE` 等待下次 `GRANT`。

## 5. 切换失败场景

| 编号 | 场景 | 触发点 | 检测 | 处理 |
| --- | --- | --- | --- | --- |
| F1 | 目标不响应 `GRANT`（进程挂了/卡死/容器未起） | GRANT | 10 s 无 `FIRST_FRAME` | NACK TIMEOUT，跳过该源，试下一个 |
| F2 | 目标拿到租约但 `SetCrtc` 失败 | SetCrtc | `EINVAL`（模式不支持）、`EBUSY`（资源未释放）、`ENODEV`（面板不在） | 目标上报 NACK + errno；出租方收回，标记该源本次失败 |
| F3 | 租约被撤后仍翻页（旧实现）或目标不认新 lease_seq | 首帧 | `PageFlip` 返回 `EACCES`/`ENOENT` 且 `lease_seq` 不匹配 | 目标自动重申请；出租方按 `BUSY`/`GRANT` 重新裁决 |
| F4 | `PAUSE` 超时，当前持有者未确认 | PAUSE | 3 s 无 `PAUSE_ACK` | 出租方仍执行 revoke（KMS 由内核保证安全），标记该源不健康 |
| F5 | 撤销失败（`drmModeRevokeLease` 返回非 0） | REVOKE | 内核错误码 | 重试一次；仍失败则保持现状并上报 `INTERNAL`，不切换 |
| F6 | 面板在切换中被拔掉/EDID 变化 | GRANT/SetCrtc | `ENODEV`，或连接器 `status=disconnected` | 中止切换，进入待机；面板回来自动重试 |
| F7 | 目标进程崩溃（OOM/段错误） | 任意 | socket EOF + `SO_PEERCRED` pid 消失 | 立即收回，跳到下一个源 |
| F8 | 两个切换请求并发 | 控制端 | 同一 `req_id` 重复或 `STATE` 不匹配 | 出租方串行化：只接受一个进行中的切换，其余回 `BUSY` |
| F9 | 协议版本不一致 | HELLO | 双方版本区间无交集 | NACK BAD_VERSION，不使用该源 |
| F10 | 旧 lease fd 残留（客户端未清理） | GRANT | 客户端上报 `lease_seq` 不匹配 | 拒绝，要求客户端重新 `LEASE_REQ` |
| F11 | 目标后端不支持该面板模式（分辨率不合） | SetCrtc | `EINVAL` | NACK MODE_UNSUPPORTED；回退到“按帧尺寸选模式”失败后进待机 |
| F12 | Kodi 本身重启 | 全局 | 垫片退出，所有 socket 关闭 | 客户端重连并重新 `HELLO`；期间显示待机 |
| F13 | fd 耗尽/租约数量超限 | LEASE_REQ | `EMFILE`/`ENFILE` | NACK INTERNAL，记录并跳过 |
| F14 | 源列表为空 | 切换/源消失 | 无可用源 | 进入待机（§6） |

## 6. 租约竞争：先到先得，不排队

- 同一时刻只有一个持有者。第二个申请者立即收到 `NACK/BUSY`，不进入任何队列。
- 申请者自行退避重试（建议指数退避 200 ms → 5 s，上限 1 次/秒）。
- 持有者主动 `LEASE_RELEASE` 或进程消失后，等待中的申请者在下一次轮询时自然获得。

## 7. 面板分辨率：识别与配置

### 7.1 识别

1. 垫片在 `PANEL_INFO` 中返回连接器当前可用模式（来自 EDID），顺序保持内核给出的顺序，首项即首选（通常是原生）。
2. 面板重插后 MUST 重新读取；模式表变化时用新的首选模式。
3. 垫片在授予租约时同时带上 `mode_index`，指向选中的模式。

### 7.2 配置

`/etc/koxide/panel.conf`（垫片与各后端共用）：

| 键 | 取值 | 说明 |
| --- | --- | --- |
| `panel_mode` | `auto` 或 `2048x1536` | auto = 用 `PANEL_INFO` 首选；显式值 = 在模式表中查找同尺寸项 |
| `hdmi_connector` | `auto` 或 `HDMI-A-1` | auto = 第一个有模式的 HDMI 连接器 |
| `osd_ms` | 整数，默认 `3000` | 切源角标显示时长 |
| `osd_text` | 可选 | 覆盖角标文案；默认用后端显示名 |

### 7.3 各后端如何对齐目标分辨率

| 后端 | 配置点 |
| --- | --- |
| `wayland` | `swaymsg output <name> mode WxH`（仅显示服务器；应用窗口是否铺满由用户负责） |
| `xvfb+pipe` / `xvfb+dma` | `Xvfb -screen 0 WxHx24` |
| `xorg+lease` | Xorg 起在租约 CRTC 上，用 `xrandr` 选目标模式 |

呈现进程在收到帧后仍 MUST 按帧尺寸匹配面板模式（`pick_mode`）；找不到同尺寸模式时回 `NACK/MODE_UNSUPPORTED`（F11）。

### 7.4 不做缩放

呈现路径不做缩放：后端渲染尺寸必须等于目标模式；不一致即视为配置错误并回退到待机。

> **非目标**：KoXide 不管理显示服务器内部的窗口。调整分辨率后应用是否仍然全屏，由客户端的 kiosk 模式、窗口管理器规则或应用自身处理。

## 8. 切源角标（OSD）

- 切源完成后，出租方发 `OSD_SHOW`（默认 3 s），文本为 `Input: <name>`（英文，i18n 后续再做）。
- X11 后端用覆盖窗口绘制，Wayland 后端用 `layer-shell` 顶部右侧 surface 绘制；均为**右上角**、半透明底、白色文字、淡出。
- 待机画面（PM5544）由垫片自己绘制，角标也由垫片绘制，文本为 `Input: Standby`。
- 切换失败时显示 `Input: <name> — no signal` 5 s，然后切回上一个源；失败的源标记为 invalid，直到手动再次选择。
- 后端未实现 OSD 时，垫片在交权前把自己的占位帧画上角标，作为降级表现。

## 9. 自动切换与待机

- 出租方维护**源列表**（按配置顺序），每项记录：backend_id、安装位、最近失败时间、退避。
- 当前源消失（F1/F7/主动退出/租约释放）时：标记失败 → 按退避跳过 → 尝试下一个可用源。
- 无可用源时进入 **STANDBY**：由垫片自己绘制待机画面（Philips PM5544 测试卡），持续到有源重新可用。
- 待机画面由垫片绘制（它是 master，任何客户端都不在时也能出图）；客户端不参与。