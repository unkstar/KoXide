# lxc-display-backends Specification

## Purpose

定义四种受支持的副屏呈现后端、它们各自声明的能力（是否保留会话），以及缓冲与帧生命周期的共同约束。

## Requirements

### Requirement: 四种后端必须都能上屏

实现 MUST 至少支持四种模式，由 `/etc/koxide/panel.conf` 的 `backend` 键选择，共用同一块副屏与同一份配置。

#### Scenario: xorg+lease

- **WHEN** 选择 `xorg+lease`
- **THEN** 客户端容器内的启动器接收 lease fd、清除 `FD_CLOEXEC` 后 exec `Xorg :N -masterfd <fd>`
- **AND** 由 Xorg 的 modesetting 驱动直接驱动副屏，画面路径上没有任何拷贝
- **AND** 该模式 MUST 在无触控、无多 X server 切换需求时使用

#### Scenario: xvfb+pipe

- **WHEN** 选择 `xvfb+pipe`
- **THEN** Xvfb 常驻，采集进程把画面写入共享 FIFO，Kodi 侧垫片读帧后翻页
- **AND** 该模式必须保留为回退路径

#### Scenario: xvfb+dma

- **WHEN** 选择 `xvfb+dma`
- **THEN** Xvfb 常驻，客户端呈现进程持有 lease，把画面写入扫描缓冲并直接 `SetCrtc`/`PageFlip`

#### Scenario: wayland

- **WHEN** 选择 `wayland`
- **THEN** sway（wlroots）以 headless 后端常驻，由用户自己的 Wayland 客户端渲染
- **AND** 呈现进程用 `zwlr_export_dmabuf` 取得合成器输出的 dma-buf，导入后直接翻页（零拷贝）

### Requirement: 每个后端必须声明会话保持能力

实现 MUST 为每个后端声明 `session_preserving`，并在握手时告知控制端。

#### Scenario: 会话保持型后端

- **WHEN** 后端是 `xvfb+pipe`、`xvfb+dma` 或 `wayland`
- **THEN** 声明 `session_preserving = true`
- **AND** 租约被撤销后该后端 MUST 保留其客户端会话，只停止提交 KMS

#### Scenario: 会话丢失型后端

- **WHEN** 后端是 `xorg+lease`
- **THEN** 声明 `session_preserving = false`
- **AND** 租约被撤销后该 Xorg 无法恢复出图，MUST 由控制端按“会话将终止”处理

### Requirement: 扫描缓冲必须是线性的

实现 MUST 只提交 i915 可扫描输出的缓冲；合成器的 tiled/compressed 缓冲 MUST NOT 直接用作扫描缓冲。

#### Scenario: 合成器默认分配 tiled

- **WHEN** Wayland 合成器以默认 modifier 分配输出缓冲
- **THEN** `AddFB2WithModifiers` 返回 `EINVAL`
- **AND** 启动合成器时必须强制线性分配（如 `WLR_EGL_NO_MODIFIERS=1`）

#### Scenario: 需要 CPU 写入的缓冲

- **WHEN** 呈现路径需要 CPU 写入扫描缓冲
- **THEN** 使用 lease fd 上的 dumb buffer 或 `/dev/dma_heap/system` 分配的 dma-buf
- **AND** 记录 `udmabuf` 需要 sealed memfd 与 `CAP_SYS_RAWIO` 的限制

### Requirement: 帧生命周期必须跟随翻页完成

呈现进程 MUST 使用帧池，并且只在该槽已不再被扫描输出时回收。

#### Scenario: 立即销毁已提交的帧

- **WHEN** 呈现进程在提交后立刻释放该帧的 dma-buf
- **THEN** 后续 `PageFlip` 返回 `ENOENT`
- **AND** 必须改为保留最近 2–3 帧，翻页成功后才回收旧槽

### Requirement: 面板模式必须按来源尺寸选择

呈现进程 MUST 根据要显示的帧尺寸选择面板模式，而不是固定使用 `modes[0]`。

#### Scenario: 来源分辨率与首选模式不同

- **WHEN** 合成器输出的尺寸与面板首选模式不一致
- **THEN** 在连接器的模式表中查找同尺寸模式并使用
- **AND** 找不到时回 `NACK/MODE_UNSUPPORTED`，由出租方进入待机（不得强推一个不匹配的模式）

### Requirement: 切换后必须提示当前输入源

实现 MUST 在切源完成后于右上角显示当前输入源角标，并在配置的时长后消失。

#### Scenario: 切换到某个后端

- **WHEN** 租约授予某后端并确认首帧
- **THEN** 右上角显示 `Input: <name>`，默认 3 秒后淡出
- **AND** 该角标不得遮挡主屏

#### Scenario: 无可用源

- **WHEN** 所有源都不可用
- **THEN** 垫片显示 PM5544 待机画面，并显示 `Input: Standby`

### Requirement: 面板分辨率必须可配置且可识别

实现 MUST 能识别面板的 EDID 首选模式，并允许用配置覆盖。

#### Scenario: 自动识别

- **WHEN** `panel_mode = auto`
- **THEN** 使用 `PANEL_INFO` 返回的首选模式，各后端据此配置自己的显示服务器

#### Scenario: 显式指定

- **WHEN** `panel_mode = 2048x1536`
- **THEN** 在模式表中查找同尺寸模式；找不到时回 `NACK/MODE_UNSUPPORTED` 并回退待机

#### Scenario: 面板重插后分辨率变化

- **WHEN** 重插后首选模式改变
- **THEN** 重新读取模式表，按新首选配置；后端渲染尺寸必须同步更新

### Requirement: 帧率必须可配置，默认 30 fps

呈现路径 MUST 支持按配置调整捕获/提交频率，默认 30 fps。

#### Scenario: 默认帧率

- **WHEN** 未显式配置
- **THEN** 以 30 fps 捕获并提交
- **AND** `koxide-setup` 的最后一步允许用户选择 1–60 fps

### Requirement: 单屏环境不得出租

当没有独立的副屏时，实现 MUST NOT 提供租约服务。

#### Scenario: 只有一块屏

- **WHEN** 只有一个已连接显示输出（或副屏配置缺失）
- **THEN** 垫片不启动租约服务，只记录日志
- **AND** 客户端收到 `NACK/NO_PANEL` 错误

### Requirement: 无配置时不得接管屏幕

垫片 MUST NOT 在没有配置的情况下猜测副屏。

#### Scenario: 首次运行

- **WHEN** `panel.conf` 不存在
- **THEN** 垫片不接管任何连接器，日志提示运行 `koxide-setup`

### Requirement: 隐藏集合必须在启动时确定

垫片 MUST 在 Kodi 首次枚举时隐藏所有非主屏连接器，而不是只隐藏当前配置的副屏。

#### Scenario: 运行中收养另一块屏

- **WHEN** 启动时隐藏了全部非主屏连接器
- **THEN** 运行中把任何一块被隐藏的屏收养为副屏，Kodi 都不会看到它
- **AND** 不需要重启 Kodi

#### Scenario: 主屏缺失

- **WHEN** 配置的主屏在启动时不存在
- **THEN** `koxide-check` 在所有已连接的屏上显示提示：`F1 = run koxide-setup`、`Esc = skip`
- **AND** F1 进入交互式 setup；Esc 或 30 秒无输入则写禁用标志并让 Kodi 启动（垫片禁用，Kodi 自行选屏）

### Requirement: 垫片必须在不重启 Kodi 的情况下响应面板插拔

实现 MUST 检测副屏连接状态的变化，并在运行中完成初始化或清理。

#### Scenario: Kodi 启动后才插上副屏

- **WHEN** Kodi 启动时副屏不存在，之后被插上
- **THEN** 垫片在巡检周期内重新 `SetCrtc` 占屏、隐藏 plane、启动租约服务
- **AND** 不需要重启 Kodi，客户端可立即申请租约

#### Scenario: 运行中拔掉副屏

- **WHEN** 正在出租的副屏被拔掉
- **THEN** 垫片撤销租约、停止租约服务、释放帧池
- **AND** 保持进程与源列表状态，面板重新插入后恢复

#### Scenario: 运行中换屏

- **WHEN** 拔掉后插入另一块屏
- **THEN** 按收养规则处理新屏（单候选自动收养、多候选提示 setup）
- **AND** 完成后恢复给上次活动的源

#### Scenario: 隐藏过滤是动态的

- **WHEN** Kodi 在运行中重新调用 `drmModeGetResources`
- **THEN** 垫片按当前状态过滤掉所有非主屏连接器
- **AND** 运行中才插上的副屏同样不可见
