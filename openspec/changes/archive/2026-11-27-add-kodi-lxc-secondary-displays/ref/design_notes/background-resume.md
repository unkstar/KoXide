# 后台/恢复协商（切换协议修订）

## 问题

当前实现里，切换是一次"撤销 + 目标反复重试申请"：

- 垫片收到 `CTL_SWITCH` → `PAUSE` 当前持有者 → `REVOKE` → 归还 CRTC → 设置 `preferred`；
- 目标客户端必须持续发 `LEASE_REQ` 才有机会拿到租约（spec 的"先到先得、不排队"）。

结果是所有未持有租约的客户端都在**空转重试**，并且每次重连都会在垫片的 agent 列表里留下一条记录，出现"一堆 wayland、都无效"。

## 修订后的语义

**让出显示的容器自行进入后台状态，等收到前台通知再申请租约。**

```
垫片                         客户端 A（当前持有）        客户端 B（待切换目标）
 |                               |                          |
 |-- CTL_SWITCH(B) ------------->|                          |
 |-- PAUSE(reason=background) -->|                          |
 |<-- PAUSE_ACK ----------------|                          |
 |-- REVOKE_LEASE -------------->|（停止扫描输出，保持连接） |
 |-- RECLAIM(自己的缓冲) -------->|                          |
 |-- RESUME ------------------------------  --------------->|
 |<------------------------- LEASE_REQ ---------------------|
 |-- GRANT(fd) -------------------------------------------->|
```

要点：

1. **PAUSE 后客户端进入后台**：停止申请租约、停止扫描输出，但**保持连接与注册**，不重连；
2. **RESUME 是唯一的前台激活信号**：只有收到 `RESUME` 才发 `LEASE_REQ`，避免所有客户端空转重试；
3. **注册靠长连接维持**：客户端不再因为 NACK 关闭 socket；垫片按名字去重，一个源只保留一条记录；
4. **会话保持后端**（wayland / xvfb*）在后台期间继续渲染（合成器照常工作），画面不丢；`xorg+lease` 属于会话丢失型，PAUSE 时由客户端自行退出 Xorg，RESUME 时重建；
5. **失败回退**：`RESUME` 之后若在 N 秒内没有 `LEASE_REQ`/`FIRST_FRAME`，垫片把该源标记为 invalid 并回报 `CTL_SWITCH` 失败（对应 spec §16 的 `no signal` 行为）。

## 协议补充

| 消息 | 方向 | 载荷 | 语义 |
|---|---|---|---|
| `PAUSE_REQ` | 垫片 → 客户端 | `timeout_ms`, `reason`（1=switch, 2=background） | 停止扫描输出；reason=2 时同时停止申请租约 |
| `PAUSE_ACK` | 客户端 → 垫片 | 无 | 已进入后台/已停止输出 |
| `RESUME` | 垫片 → 客户端 | 无 | 你被选中，现在可以申请租约 |
| `LEASE_REQ` | 客户端 → 垫片 | 无 | 仅在「前台」状态下发送 |

`RESUME` 复用现有 `KXP_RESUME` 类型；`PAUSE_REQ` 增加 `reason` 字段（此前为保留字段）。

## 待实现

- [ ] 垫片：`CTL_SWITCH` 时向目标发 `RESUME`；授予成功后向其他已注册 agent 广播 `PAUSE(reason=background)`；
- [ ] 垫片：按名字去重，一个 agent 名只保留一条连接记录；
- [ ] `wl-present` / `kx-xvfb` / `kx-xorg`：收到 `PAUSE(background)` 后停止申请并保持连接；收到 `RESUME` 后再申请；
- [ ] `koxide-ctl switch --wait <秒>`：等待目标成为 holder，超时返回非零；
- [ ] Kodi 插件：切换失败时弹 `no signal` 提示并回退到上一个源。
