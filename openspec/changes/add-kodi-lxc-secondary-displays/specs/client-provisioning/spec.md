# KoXide 客户端接入与自检

## Purpose

规定 Kodi 侧与客户端容器两侧的交付形态，以及用户把客户端配置起来所需的最小操作与自检能力。

## ADDED Requirements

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
