# client-provisioning Specification

## Purpose

规定 Kodi 侧与客户端容器两侧的交付形态，以及用户把客户端配置起来所需的最小操作与自检能力。

## Requirements

### Requirement: Kodi 侧交付物必须是最小集

实现 MUST 只要求三样东西即可启用：一个 PRELOAD 共享库、一个配置文件、Kodi 启动前的环境变量。

#### Scenario: Kodi 启用副屏

- **WHEN** 运维在 Kodi 的 systemd drop-in 中设置 `LD_PRELOAD` 与 `KOXIDE_CONF`
- **THEN** Kodi 启动后垫片接管副屏，客户端可按协议申请租约
- **AND** 不修改 Kodi 自身的配置或插件

### Requirement: 客户端必须能一条命令接入

实现 MUST 提供幂等的安装入口，一条命令完成安装、配置、启用与自检。

#### Scenario: 安装到客户端容器

- **WHEN** 用户执行 `koxide-install-client --backend wayland --panel-mode auto`
- **THEN** 安装 `koxide-agent`、写入 `/etc/koxide/agent.conf`、启用 `koxide-agent.service`
- **AND** 自动执行 `doctor` 并打印每项结果

#### Scenario: 重复安装

- **WHEN** 再次执行同一命令
- **THEN** 不重复写配置、不产生重复服务、不破坏已有租约

### Requirement: 安装脚本必须可解释、可回滚

安装入口 MUST 声明它对宿主 LXC 配置的每一处修改，并支持撤销。

#### Scenario: 修改 LXC 配置

- **WHEN** 安装需要绑定 `/opt/panel`、`/dev/dri/renderD128`、`/dev/input/event*`、`/run/udev`
- **THEN** 每一行修改 MUST 打印出来，并可被 `--revert` 撤销

### Requirement: doctor 必须给出可执行的结论

`koxide-agent doctor` MUST 在 10 秒内逐项报告通过/失败，并给出修复建议。

#### Scenario: 自检失败

- **WHEN** 任一项失败（socket 不可达、版本不匹配、模式不存在、租约 BUSY、权限不足等）
- **THEN** 输出失败原因与下一步建议
- **AND** 退出码非 0

#### Scenario: 自检通过

- **WHEN** 全部检查通过
- **THEN** 退出码为 0，并打印当前后端、目标分辨率与租约状态

### Requirement: 文档必须覆盖四种后端

实现 MUST 提供一份客户端接入文档，覆盖四种后端各自的依赖、步骤与常见故障。

#### Scenario: 用户按文档接入

- **WHEN** 用户按文档选择任一后端
- **THEN** 文档说明该后端需要的设备、容器绑定、启动参数与验证方法
- **AND** 列出该后端特有的限制（`xorg+lease` 无热切换、`wayland` 不用 libinput 等）

### Requirement: 屏幕配置必须由交互式工具产生

用户 MUST NOT 被要求手写连接器名或显示器型号；主副屏的身份 MUST 通过交互式确认产生。

#### Scenario: 首次配置

- **WHEN** 用户运行 `koxide-setup`
- **THEN** 工具依次在每个候选连接器上显示大号编号，请用户确认"几号屏是主屏、几号屏是副屏"
- **AND** 自动写入 `panel.conf`，用户不需要输入任何 ID

#### Scenario: setup 完成

- **WHEN** `koxide-setup` 成功写回配置
- **THEN** 默认自动启动 Kodi，闭环结束
- **AND** `--no-start` 时由调用方负责启动；中途取消则恢复运行前状态

#### Scenario: 配置与硬件不匹配

- **WHEN** 启动时配置记录的连接器/EDID 与实际不符（换线、换屏）
- **THEN** 垫片记录错误并进入待机，MUST NOT 猜测屏幕
- **AND** 提示重新运行 `koxide-setup`

#### Scenario: 多块同型号屏

- **WHEN** 两个连接器的 EDID 完全相同
- **THEN** 仍能通过点亮编号区分，并在配置中记录连接器路径

### Requirement: 换屏与热插拔必须尽量免配置

实现 MUST 按“角色 + EDID 指纹”绑定副屏，并在无歧义时自动收养新屏。

#### Scenario: 换上另一块屏（单候选）

- **WHEN** 原副屏不在位，且当前只有一个候选副屏
- **THEN** 自动收养该屏：更新绑定、写回配置、日志记录
- **AND** 用户不需要重新运行 `koxide-setup`

#### Scenario: 多候选无法判断

- **WHEN** 原副屏不在位，且有多个候选副屏
- **THEN** 进入待机并提示运行 `koxide-setup --reconfigure` 或 `koxide-ctl assign <n> secondary`
- **AND** 不得猜测

#### Scenario: 换到另一个端口

- **WHEN** 同一块屏插到不同的连接器
- **THEN** 仍按 EDID 指纹识别为同一块屏，绑定不变

#### Scenario: 重新绑定

- **WHEN** 用户执行 `koxide-ctl assign <n> secondary`
- **THEN** 立即生效并持久化，不需要重启 Kodi

### Requirement: 多副屏的 agent 必须声明所服务的副屏编号

`koxide-agent` MUST 从配置读取 `panel_id` 并只服务该副屏。

#### Scenario: 副屏编号绑定

- **WHEN** `agent.conf` 中 `panel_id = 1`
- **THEN** agent 只申请 1 号副屏的租约
- **AND** 对 1 号副屏的 `PAUSE`/`GRANT`/`OSD_SHOW` 才被处理

### Requirement: 收养后必须恢复到上次的源

自动收养完成后，若“上次源”仍然有效，实现 MUST 自动把租约重新授给它。

#### Scenario: 换屏后恢复

- **WHEN** 副屏被换掉并完成自动收养
- **THEN** 约 2 秒后自动把租约授给上次活动的源
- **AND** 若该源已被标记 invalid，则保持待机

### Requirement: 触摸绑定必须跟随面板角色

触摸设备 MUST 按配置的 `touch_match` 绑定到面板角色，而不是固定 event 号。

#### Scenario: 换屏后触摸设备变化

- **WHEN** 新面板没有匹配的触摸设备
- **THEN** 触摸自动禁用并记录
- **AND** 不把事件投递给错误的源

### Requirement: 主屏缺失时必须给出可见提示与选择

实现 MUST 在 Kodi 启动前检查主屏，缺失时在所有已连接屏上提示，并允许用户选择下一步。

#### Scenario: 主屏未接

- **WHEN** `koxide-check` 发现配置的主屏不在位
- **THEN** 在每一块已连接的屏上显示：
  `F1 = run koxide-setup`、`Esc = skip (Kodi chooses the screen)`

#### Scenario: 用户按 F1

- **WHEN** 用户按 F1
- **THEN** 直接进入 `koxide-setup`（屏幕上的交互式配置，同时读键盘 evdev）
- **AND** 完成后写回配置并让 Kodi 启动

#### Scenario: 用户按 Esc 或超时

- **WHEN** 用户按 Esc，或 30 秒无输入
- **THEN** 写 `/run/koxide/disabled` 标志并让 Kodi 启动
- **AND** 垫片在初始化时看到该标志即完全禁用（不隐藏连接器、不建立租约服务），由 Kodi 自行选择屏幕

#### Scenario: 下次启动

- **WHEN** 机器重启
- **THEN** `/run` 下的禁用标志清除，按正常流程重新检查主屏
