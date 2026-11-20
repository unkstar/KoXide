# KoXide 会话恢复与选路

## Purpose

记录三种后端在租约丢失、切换与出租方重启时的实际恢复行为，作为选路与验收依据。

## ADDED Requirements

### Requirement: 常驻显示服务器模型优先

实现 MUST 让显示服务器常驻，把“上屏能力”收敛到可替换的呈现进程。

#### Scenario: 租约被撤销

- **WHEN** 副屏租约被出租方撤销
- **THEN** 呈现进程停止提交 KMS 并保持运行
- **AND** 显示服务器（Xvfb / sway）与其客户端会话不受影响
- **AND** 重新授予租约后，原会话无需重建即可恢复出图

### Requirement: 恢复结论必须区分会话与显示

实验 MUST 分别记录显示服务器进程、客户端会话、物理输出三者的状态。

#### Scenario: 路线 A（客户端 Xorg 直接驱屏）

- **WHEN** Xorg 通过 `-masterfd` 持有租约后被撤销
- **THEN** 进程与 X 连接仍在，但所有 KMS 调用失败（如 `Configure crtc 0 failed`）
- **AND** 结论记为“需要重建 Xorg、X11 会话丢失”，不作为产品形态保留

#### Scenario: 出租方重启

- **WHEN** Kodi 重启导致租约全部失效
- **THEN** 呈现进程退出并由服务管理器拉起，重新申请租约
- **AND** 显示服务器与其会话在呈现进程重启前后保持存活
