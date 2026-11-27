# 后台/恢复协议的离线验证计划

## 为什么离线验证

在生产面板上直接验证新协议，任何状态机缺陷都会导致黑屏，回滚成本高。
改为用独立测试工具 + 假客户端，在不接管真实 CRTC 的前提下验证垫片的会话管理逻辑。

## 状态机（垫片侧）

```
每个 agent：IDLE（注册未申请） → REQUESTING（已发 LEASE_REQ） → HOLDER → BACKGROUND

事件：
  HELLO(name)             → 注册；若同名已存在，关闭旧连接（不动 HOLDER）
  LEASE_REQ 且无租约       → 若 name == preferred 或 preferred 为空 → GRANT，否则 NACK(BUSY)
  LEASE_REQ 且有租约       → NACK(BUSY)
  CTL_SWITCH(name)        → preferred = name；向 name 发 RESUME；若当前 holder != name → PAUSE(holder) → REVOKE → 归还 CRTC
  GRANT 完成               → 向其他 agent 广播 PAUSE(background)
  holder 断开              → 清租约 + 归还 CRTC；**仅当 preferred 为空**时广播 RESUME
  PING 每 2s               → 6s 无任何消息且非 holder → 清理
```

## 必须覆盖的用例

| 编号 | 场景 | 期望 |
|---|---|---|
| T1 | 单源：注册 → 申请 → 授予 | holder = A |
| T2 | 双源：A 持有，B 申请 | B 收到 NACK(BUSY)，租约不变 |
| T3 | `switch B`：B 已注册 | A 收 PAUSE → ACK → 租约撤销 → B 收 RESUME → B 申请 → 授予 |
| T4 | `switch C`（未注册） | 拒绝，租约不变 |
| T5 | A 崩溃（断连） | 租约归还；preferred 为空时广播 RESUME，B 可拿到 |
| T6 | 切换过程中旧源提前申请 | 不得抢到（preferred 保护） |
| T7 | 后台死锁 | 客户端后台 10s 后仍重试一次，或垫片空闲 5s 广播 RESUME |
| T8 | 同名重复注册 | 只保留一条，且不踢掉 holder |

## 工具

1. `kx-fake-agent`：命令行测试客户端，参数 `--name` `--request` `--ack-pause`，打印收到的每条消息（用于 T1–T6）；
2. 用 `drmModeCreateLease` 的真实路径，但租约授予给 fake agent 后立即释放，不实际扫描输出（不点亮面板）；
3. 每个用例脚本化，输出 PASS/FAIL，可重复跑。

## 收敛标准

- T1–T8 全绿；
- 再在真实面板上做一次 `wayland ↔ xvfb-pipe` 切换，确认画面恢复 < 3s。
