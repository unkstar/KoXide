# x11-session-recovery Specification

## Purpose

记录各后端在租约丢失、切换与出租方重启时的实际恢复行为，作为选路与验收依据。

## Requirements

### Requirement: 常驻显示服务器模型优先

实现 MUST 让显示服务器常驻，把“上屏能力”收敛到可替换的呈现进程。

#### Scenario: 租约被撤销（会话保持型后端）

- **WHEN** 副屏租约被出租方撤销，后端是 `xvfb+pipe`、`xvfb+dma` 或 `wayland`
- **THEN** 呈现进程停止提交 KMS 并保持运行
- **AND** 显示服务器与其客户端会话不受影响
- **AND** 重新授予租约后，原会话无需重建即可恢复出图

#### Scenario: 租约被撤销（xorg+lease）

- **WHEN** 后端是 `xorg+lease` 且租约被撤销
- **THEN** Xorg 进程与 X 连接仍在，但所有 KMS 调用失败
- **AND** 该 X 会话无法恢复出图，必须重启 Xorg 才能重新上屏
- **AND** 结论记为“会话丢失”，控制端在切换前必须提示

### Requirement: 恢复结论必须区分会话与显示

实验 MUST 分别记录显示服务器进程、客户端会话、物理输出三者的状态。

#### Scenario: 出租方重启

- **WHEN** Kodi 重启导致租约全部失效
- **THEN** 呈现进程退出并由服务管理器拉起，重新申请租约
- **AND** 会话保持型后端的显示服务器与其会话在呈现进程重启前后保持存活
- **AND** `xorg+lease` 由启动器在重新获得租约后重建 Xorg

### Requirement: 选路必须按场景而非单一性能

实现 MUST 按“是否需要触控、是否需要多后端切换、是否追求最大兼容性”选择后端。

#### Scenario: 无触控、无切换需求

- **WHEN** 副屏只服务一个 X 应用且不需要热切换
- **THEN** 允许选择 `xorg+lease`，获得零拷贝与最完整的 X 兼容性

#### Scenario: 需要触控或热切换

- **WHEN** 需要触摸输入或在多个后端之间切换
- **THEN** MUST 选择会话保持型后端（`xvfb+pipe`、`xvfb+dma`、`wayland`）
