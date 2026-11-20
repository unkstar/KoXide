# KoXide 副屏配置、枚举与协商切换

## Purpose

定义三种后端共用的一套归属与切换契约：同一时刻只有一个提交方，切换只转移租约，不重启显示服务器。

## ADDED Requirements

### Requirement: 同一屏幕至多一个有效持有者

出租方 MUST 保证同一时刻只有一个 lease 持有者，并对重复申请给出确定结果。

#### Scenario: 第二个客户端申请同一屏幕

- **WHEN** 已有活跃持有者时另一个客户端申请同一副屏
- **THEN** 出租方用 `SO_PEERCRED` 判定旧持有者进程仍存活后回复 `BUSY`
- **AND** 不撤销现有租约

#### Scenario: 旧持有者进程已消失

- **WHEN** 新申请到达而旧持有者的进程已不存在
- **THEN** 出租方撤销旧租约、收回 CRTC，并把新租约交给申请者

### Requirement: 切换必须保留显示服务器

模式切换 MUST NOT 重启 Xvfb 或 Wayland 合成器；只允许转移 lease 与重建呈现进程。

#### Scenario: 从 xvfb+pipe 切到 wayland

- **WHEN** 触发切换
- **THEN** 依次执行 `PAUSE`（当前持有者停帧并报告最后帧号）、撤销租约、`GRANT` 新租约、确认首帧
- **AND** Xvfb 与 sway 都保持运行，原 X11/Wayland 会话保留

#### Scenario: 从 wayland 切回 xvfb+dma

- **WHEN** 反向切换
- **THEN** sway 继续运行并保留 Chromium 会话，仅呈现进程停止提交 KMS
- **AND** 切回后原窗口不需要重建

#### Scenario: 切换超时

- **WHEN** `PAUSE` 3 秒或 `GRANT` 10 秒内未完成
- **THEN** 出租方按失败处理，保持在安全的一侧并记录原因

### Requirement: 租约丢失后必须重新申请

客户端 MUST NOT 复用被撤销的 lease fd。

#### Scenario: Kodi 重启

- **WHEN** 出租方进程退出
- **THEN** 客户端检测到连接关闭或 socket inode 变化，退出并由服务管理器重新拉起
- **AND** 重新申请新租约，而不是复用旧 fd
