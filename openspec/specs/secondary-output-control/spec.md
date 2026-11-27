# secondary-output-control Specification

## Purpose

定义四种后端共用的一套归属与切换契约：同一时刻只有一个提交方；会话保持型后端之间切换不重启显示服务器；会话丢失型后端必须在切换前明确告知。

## Requirements

### Requirement: 同一屏幕至多一个有效持有者

出租方 MUST 保证同一时刻只有一个 lease 持有者，并对重复申请给出确定结果。

#### Scenario: 第二个客户端申请同一屏幕

- **WHEN** 已有活跃持有者时另一个客户端申请同一副屏
- **THEN** 出租方用 `SO_PEERCRED` 判定旧持有者进程仍存活后回复 `BUSY`
- **AND** 不撤销现有租约

#### Scenario: 旧持有者进程已消失

- **WHEN** 新申请到达而旧持有者的进程已不存在
- **THEN** 出租方撤销旧租约、收回 CRTC，并把新租约交给申请者

### Requirement: 会话保持型后端之间切换必须保留显示服务器

模式切换 MUST NOT 重启 Xvfb 或 Wayland 合成器；只允许转移 lease 与重建呈现进程。

#### Scenario: 从 xvfb+pipe 切到 wayland

- **WHEN** 触发切换
- **THEN** 依次执行 `PAUSE`（当前持有者停帧并报告最后帧号）、撤销租约、`GRANT` 新租约、确认首帧
- **AND** Xvfb 与 sway 都保持运行，原 X11/Wayland 会话保留

#### Scenario: 从 wayland 切回 xvfb+dma

- **WHEN** 反向切换
- **THEN** sway 继续运行并保留原有 Wayland 客户端会话，仅呈现进程停止提交 KMS

#### Scenario: 切换超时

- **WHEN** `PAUSE` 3 秒或 `GRANT` 10 秒内未完成
- **THEN** 出租方按失败处理，保持在安全的一侧并记录原因

### Requirement: 会话丢失型切换必须显式确认

`xorg+lease` 的租约一旦转移，该 X 会话不可恢复；控制端 MUST 在切换前告知。用户在 Kodi 源菜单中选择该切换即视为确认。

#### Scenario: 从 xorg+lease 切走

- **WHEN** 当前持有者是 `xorg+lease` 且控制端请求切换
- **THEN** 控制端 MUST 在菜单项中标注“该 X 会话将终止”，用户选择后才撤销租约
- **AND** 切换完成后原 Xorg 进程必须退出或被重建，不得继续持有失效 fd

#### Scenario: 切到 xorg+lease

- **WHEN** 目标后端是 `xorg+lease`
- **THEN** 出租方授予新租约，启动器 exec 新 Xorg
- **AND** 首帧确认 = 新 Xorg 完成首次 modeset

### Requirement: 租约丢失后必须重新申请

客户端 MUST NOT 复用被撤销的 lease fd。

#### Scenario: Kodi 重启

- **WHEN** 出租方进程退出
- **THEN** 客户端检测到连接关闭或 socket inode 变化，退出并由服务管理器重新拉起
- **AND** 重新申请新租约，而不是复用旧 fd

#### Scenario: 租约是否仍归自己

- **WHEN** 客户端在 KMS 操作失败后需要判断租约状态
- **THEN** 尝试申请新租约：成功说明旧租约已失效；返回 `BUSY` 说明租约仍归自己
- **AND** 不得仅凭 `drmModeGetLease` 的返回值判断

### Requirement: 手动切换必须可发现、可回退

实现 MUST 在 Kodi 内提供副屏源选择入口，并在切换失败时给出可见反馈。

#### Scenario: 用户在 Kodi 内选择源

- **WHEN** 用户从 Kodi 的副屏源菜单选择某个后端
- **THEN** 出租方按顺序执行切换，成功显示 `Input: <name>`
- **AND** 失败时显示 `Input: <name> — no signal` 约 5 秒，然后切回上一个源

#### Scenario: 源被标记失效

- **WHEN** 某个源切换失败
- **THEN** 该源标记为 invalid，不再参与自动切换
- **AND** 直到用户手动再次选择它才重新可用

#### Scenario: 主屏不在候选列表

- **WHEN** 垫片识别出 Kodi 正在使用的主屏
- **THEN** 该连接器 MUST NOT 出现在副屏源菜单中

### Requirement: 控制通道必须限定访问者

租赁 socket 与触摸注入 MUST 限定为受信任的进程。

#### Scenario: socket 权限

- **WHEN** 创建 `/opt/panel/lease.sock`
- **THEN** 权限为 `0660`，属组 `koxide`，仅该组成员可连接

#### Scenario: 触摸注入来源

- **WHEN** 收到触摸注入连接
- **THEN** 只接受宿主触摸桥的 peer，其他来源一律拒绝
